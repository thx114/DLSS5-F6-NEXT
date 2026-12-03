param([string]$Dxc, [string]$SpirvDxc)
$ErrorActionPreference = 'Stop'
$tools = Join-Path $PSScriptRoot '../../shader_tools'
$compiler = & "$tools/Resolve-Dxc.ps1" -Dxc $Dxc -RequireDxv
if (!$SpirvDxc) { $SpirvDxc = $compiler.Dxc }
$shader = Join-Path $PSScriptRoot 'dlssnr_layer_resolution.hlsl'
$scratch = Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString())
[IO.Directory]::CreateDirectory($scratch) | Out-Null
try {
    foreach ($kind in 'dxil','spirv') {
        $binary = Join-Path $scratch $kind
        $symbol = 'dlssnr_layer_resolution_cso'
        if ($kind -eq 'dxil') {
            & $compiler.Dxc -T cs_6_0 -E CSMain -O3 -Qstrip_debug -Qstrip_reflect $shader -Fo $binary
            if ($LASTEXITCODE) { throw 'Layer resolution DXIL compilation failed' }
            & $compiler.Dxv $binary
        } else {
            $symbol = 'dlssnr_layer_resolution_spv'
            & $SpirvDxc -spirv -fvk-use-dx-layout -D VK_MODE -T cs_6_0 -E CSMain -O3 $shader -Fo $binary
        }
        if ($LASTEXITCODE) { throw "$kind validation or compilation failed" }
        $bytes = [IO.File]::ReadAllBytes($binary)
        $lines = for ($offset = 0; $offset -lt $bytes.Length; $offset += 16) {
            '    ' + (($bytes[$offset..([Math]::Min($offset + 15, $bytes.Length - 1))] | ForEach-Object { '0x{0:x2}' -f $_ }) -join ', ') + ','
        }
        [IO.File]::WriteAllText("$PSScriptRoot/$symbol.h", "#pragma once`ninline constexpr unsigned char $symbol[] = {`n" + ($lines -join "`n") + "`n};`n")
    }
} finally {
    foreach ($name in 'dxil','spirv') { Remove-Item -LiteralPath (Join-Path $scratch $name) -ErrorAction SilentlyContinue }
    [IO.Directory]::Delete($scratch)
}
