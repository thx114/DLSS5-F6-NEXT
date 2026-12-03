param([string]$Dxc)

$ErrorActionPreference = 'Stop'
$tools = Join-Path $PSScriptRoot '../../shader_tools'
$compiler = & "$tools/Resolve-Dxc.ps1" -Dxc $Dxc -RequireDxv
$shader = Join-Path $PSScriptRoot 'dlssnr_finished_residual.hlsl'
$entries = @(
    @{ Name = 'dlssnr_finished_residual'; Entry = 'CSMain'; Defines = @() },
    @{ Name = 'dlssnr_finished_residual_inspect'; Entry = 'CSInspect'; Defines = @('-D', 'FINISHED_RESIDUAL_INSPECT') }
)
foreach ($variant in $entries) {
    $binary = Join-Path $PSScriptRoot ($variant.Name + '_Shader.cso')
    $header = Join-Path $PSScriptRoot ($variant.Name + '_Shader.h')
    $defines = $variant.Defines
    & $compiler.Dxc -T cs_6_0 -E $variant.Entry -O3 -Qstrip_debug -Qstrip_reflect @defines $shader -Fo $binary
    if ($LASTEXITCODE -ne 0) { throw "DXIL compilation failed: $($variant.Entry)" }
    & $compiler.Dxv $binary
    if ($LASTEXITCODE -ne 0) { throw "DXIL validation failed: $($variant.Entry)" }
    & python "$tools/create_header.py" $binary $header ($variant.Name + '_cso')
    if ($LASTEXITCODE -ne 0) { throw "DXIL header generation failed: $($variant.Entry)" }
}
