param([string]$BuildDir = (Join-Path $PSScriptRoot '../../../../build/nr-endpoint-cross-shaders'), [string]$Dxc)

$ErrorActionPreference = 'Stop'
$tools = Join-Path $PSScriptRoot '../../shader_tools'
$compiler = & "$tools/Resolve-Dxc.ps1" -Dxc $Dxc -RequireDxv
$shader = Join-Path $PSScriptRoot 'dlssnr_endpoint_cross.hlsl'
$binary = Join-Path $BuildDir 'dlssnr_endpoint_cross_Shader.cso'
$header = Join-Path $PSScriptRoot 'dlssnr_endpoint_cross_Shader.h'
$null = New-Item $BuildDir -ItemType Directory -Force
& $compiler.Dxc -T cs_6_0 -E CSEndpointCross -O3 -WX -Qstrip_debug -Qstrip_reflect $shader -Fo $binary
if ($LASTEXITCODE -ne 0) { throw 'Endpoint Cross DXIL compilation failed' }
& $compiler.Dxv $binary
if ($LASTEXITCODE -ne 0) { throw 'Endpoint Cross DXIL validation failed' }
& python "$tools/create_header.py" $binary $header 'dlssnr_endpoint_cross_cso'
if ($LASTEXITCODE -ne 0) { throw 'Endpoint Cross DXIL header generation failed' }
