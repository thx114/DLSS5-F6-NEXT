[CmdletBinding()]
param([switch]$GenshinOnly, [string]$Dxc)

$ErrorActionPreference = 'Stop'
$tools = Join-Path $PSScriptRoot '../../shader_tools'
$compiler = & "$tools/Resolve-Dxc.ps1" -Dxc $Dxc -RequireDxv
$motion = Join-Path $PSScriptRoot '../../../motion'
$build = New-Item -Force -ItemType Directory (Join-Path $PSScriptRoot '../../../../build/nr-rejection-shaders')
$variants = if ($GenshinOnly) { 'endpoint','explain' } else { 'guide','endpoint','explain' }
$prefix = if ($GenshinOnly) { 'nr_genshin' } else { 'nr_tuned' }
foreach ($name in $variants) {
    $array = "${prefix}_$name"
    $binary = Join-Path $build "$array.cso"
    $extra = @('-D','NR_TUNED=1')
    if ($GenshinOnly) { $extra += '-D','NR_GENSHIN_BUILDING=1' }
    $entry = 'CSEndpointCross'; $source = "$PSScriptRoot/dlssnr_endpoint_cross.hlsl"; $header = "$PSScriptRoot/$array.h"
    if ($name -eq 'guide') { $extra += '-Gis'; $entry = 'FinishedGuide'; $source = "$motion/OpticalFlow_FinishedGuide.hlsl"; $header = "$motion/OpticalFlow_TunedGuide_Dxil.h" }
    if ($name -eq 'explain') { $extra += '-D','NR_EXPLAIN=1' }
    & $compiler.Dxc -E $entry -T cs_6_0 -O3 -WX -Qstrip_debug -Qstrip_reflect @extra $source -Fo $binary
    if ($LASTEXITCODE) { throw "compile $name failed" }
    & $compiler.Dxv $binary
    if ($LASTEXITCODE) { throw "validate $name failed" }
    & python "$tools/create_header.py" $binary $header $array
    if ($LASTEXITCODE -or !(Test-Path $header)) { throw "embed $name failed" }
}
