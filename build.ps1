#requires -Version 7.0
<#
Public Release x64 build. Builds OptiScaler.dll, without the optional private MOD component.
  pwsh -NoProfile -File ./build.ps1
  pwsh -NoProfile -File ./build.ps1 -Clean -Jobs 8
This entry builds the DLL; deployment and release packaging are separate actions.
#>
[CmdletBinding()]
param(
    [switch]$Clean,
    [switch]$Relink,
    [ValidateRange(1, 64)]
    [int]$Jobs = [Math]::Min(8, [Environment]::ProcessorCount),
    [string]$IntermediateRoot,
    [string]$OutputDirectory,
    [string]$MSBuildPath = 'D:/VS2022BuildTools/MSBuild/Current/Bin/amd64/MSBuild.exe'
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false

$root = $PSScriptRoot
$build = Join-Path $root 'build'
$intermediate = $build
if (![string]::IsNullOrWhiteSpace($IntermediateRoot)) {
    $intermediate = Join-Path ([IO.Path]::GetFullPath($IntermediateRoot)) 'standard'
}
$objDir = Join-Path $intermediate 'obj'
$outDir = if ($OutputDirectory) { [IO.Path]::GetFullPath($OutputDirectory) } else { Join-Path $build 'out' }
$tempDir = Join-Path $intermediate 'temp'
$versionDir = Join-Path $intermediate 'version'
$log = Join-Path $build 'msbuild.log'
$msbuild = $MSBuildPath
$project = Join-Path $root 'OptiScaler/OptiScaler.vcxproj'
$artifact = Join-Path $outDir 'OptiScaler.dll'

foreach ($required in @($project, (Join-Path $root 'external'), $msbuild)) {
    if (!(Test-Path -LiteralPath $required)) { throw "Missing required path: $required" }
}

if ($Clean) {
    # These are the selected absolute intermediate folders and build output.
    foreach ($directory in @($objDir, $tempDir)) {
        if (Test-Path -LiteralPath $directory) {
            $item = Get-Item -LiteralPath $directory -Force
            if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) {
                throw "Refusing to clean a linked build directory: $directory"
            }
            Remove-Item -LiteralPath $item.FullName -Recurse -Force
        }
    }
}
foreach ($directory in @($build, $objDir, $outDir, $tempDir, $versionDir)) {
    $null = [IO.Directory]::CreateDirectory($directory)
}
$commit = & git -C $root rev-parse --short=8 HEAD 2>$null
if ($LASTEXITCODE -ne 0) { $commit = 'public' }
$date = [DateTime]::UtcNow.ToString('yyyyMMdd_HHmmss')
[IO.File]::WriteAllLines((Join-Path $versionDir 'f6_lib_build_version.h'), @(
    "#define VER_BUILD_DATE `"$date`"",
    "#define VER_BUILD_COMMIT `"$commit`""
), [Text.Encoding]::ASCII)

$savedEnvironment = @{}
foreach ($name in @('TEMP', 'TMP', '_CL_', 'VSLANG')) {
    $savedEnvironment[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
}
$savedEncoding = [Console]::OutputEncoding
$buildExit = -1
$timer = [Diagnostics.Stopwatch]::StartNew()
try {
    $env:TEMP = $tempDir
    $env:TMP = $tempDir
    $env:_CL_ = "/MP$Jobs /FS"
    # English native diagnostics avoid GBK/UTF-8 decoding mismatches. The file
    # logger writes UTF-8 directly, independently of shell console decoding.
    $env:VSLANG = '1033'
    [Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
    $buildArguments = @(
        $project,
        '/nologo', '/t:Build', '/p:Configuration=Release', '/p:Platform=x64',
        '/m:1', '/verbosity:minimal',
        "/p:SolutionDir=$root/", "/p:IntDir=$objDir/", "/p:OutDir=$outDir/",
        '/p:F6LibRelease=true', "/p:TargetPath=$artifact", "/p:F6VersionInclude=$versionDir",
        "/p:F6LinkThreads=$([Math]::Min(8, $Jobs))",
        '/p:PreBuildEventUseInBuild=false', '/p:PostBuildEventUseInBuild=false',
        '/fileLogger', "/fileLoggerParameters:LogFile=$log;Verbosity=normal;Encoding=UTF-8"
    )
    if ($Relink) { $buildArguments += '/p:Link_MinimalRebuildFromTracking=false' }
    Write-Host "Building Release x64 with $Jobs compiler workers"
    Push-Location -LiteralPath $root
    try {
        & $msbuild @buildArguments
        $buildExit = $LASTEXITCODE
    } finally {
        Pop-Location
    }
} finally {
    $timer.Stop()
    foreach ($name in $savedEnvironment.Keys) {
        [Environment]::SetEnvironmentVariable($name, $savedEnvironment[$name], 'Process')
    }
    [Console]::OutputEncoding = $savedEncoding
}

Write-Host ("MSBuild exit {0} after {1:hh\:mm\:ss}" -f $buildExit, $timer.Elapsed)
if ($buildExit -ne 0) { exit $buildExit }
if (!(Test-Path -LiteralPath $artifact -PathType Leaf)) {
    throw "Build reported success but the DLL is missing: $artifact"
}
$dll = Get-Item -LiteralPath $artifact
$newerLinkInputs = @(Get-ChildItem -LiteralPath $objDir -File |
    Where-Object { $_.Extension -in '.obj', '.res' -and $_.LastWriteTimeUtc -gt $dll.LastWriteTimeUtc })
if ($newerLinkInputs.Count -gt 0) {
    throw "The DLL predates $($newerLinkInputs.Count) compiled link inputs. Run again with -Relink to refresh linker tracking."
}
Write-Host "Artifact: $($dll.FullName)"
Write-Host "  size: $($dll.Length) bytes"
Write-Host "  mtime UTC: $($dll.LastWriteTimeUtc.ToString('O'))"
Write-Host "Log: $log"
exit 0
