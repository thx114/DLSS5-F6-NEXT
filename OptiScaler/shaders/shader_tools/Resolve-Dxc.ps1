param([string]$Dxc, [switch]$RequireDxv)

if (!$Dxc) {
    $directory = $env:F6_DXC_HOME
    if (!$directory) { $directory = [IO.File]::ReadAllText((Join-Path $PSScriptRoot 'dxc-home.txt')).Trim() }
    $Dxc = [IO.Path]::Combine($directory, 'dxc.exe')
}
if ($Dxc -notmatch '^(?:[a-z]:[/\\]|[/\\]{2})' -or [IO.Path]::GetFileName($Dxc) -ine 'dxc.exe') {
    throw 'Specify an absolute dxc.exe path with -Dxc, or an absolute DXC directory with F6_DXC_HOME.'
}
$Dxc = [IO.Path]::GetFullPath($Dxc)
$directory = [IO.Path]::GetDirectoryName($Dxc)
$required = @('dxc.exe', 'dxcompiler.dll', 'dxil.dll')
if ($RequireDxv) { $required += 'dxv.exe' }
foreach ($name in $required) {
    $file = Join-Path $directory $name
    if (!(Test-Path -LiteralPath $file -PathType Leaf)) {
        throw "Missing DXC toolchain file: $file. Set F6_DXC_HOME or specify -Dxc for a complete toolchain."
    }
}
[pscustomobject]@{ Dxc = $Dxc; Dxv = (Join-Path $directory 'dxv.exe') }
