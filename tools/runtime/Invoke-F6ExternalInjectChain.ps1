<#
.SYNOPSIS
    Starts a game executable and injects an ordered list of user-supplied DLLs.

.DESCRIPTION
    Local helper for chains in which more than one module must be resident before
    the host module initialises. Two practical cases:

      * an external frame-generation provider that replaces the DLSS-G runtime and
        therefore has to hook LoadLibrary before the host resolves nvngx_dlssg;
      * a plugin DLL that exposes in-process settings and is not loaded by the host.

    The script does not ship, copy or modify any injected DLL, and it does not
    touch the launcher database, profiles or presets. Every entry is an absolute
    path supplied by the caller; nothing is discovered implicitly.

    Requires an already elevated PowerShell session, mirroring
    Invoke-ExactGameEntry.ps1.

.PARAMETER GameExe
    Absolute path of the game executable to start.

.PARAMETER Entries
    Ordered array of hashtables. Keys: Name (string), Path (absolute string),
    DelayMs (wait after this entry, 0-60000), Required (bool, default true).

.PARAMETER StartupGraceMs
    Wait after process creation before the first injection. Default 120.

.PARAMETER RetryCount
    Injection attempts per entry. Default 3.

.PARAMETER RetryDelayMs
    Delay between attempts. Default 250.

.PARAMETER WorkingDirectory
    Process working directory. Defaults to the directory of GameExe.

.PARAMETER LogPath
    Log file. Defaults to %TEMP%\f6-inject-chain-<utc>\inject-chain.log.

.EXAMPLE
    pwsh -NoProfile -File .\tools\runtime\Invoke-F6ExternalInjectChain.ps1 `
        -GameExe 'D:\Games\Genshin Impact Game\YuanShen.exe' `
        -Entries @(
            @{ Name='external-fg'; Path='D:\mods\dlssg-sm86\version.dll';                         DelayMs=250 },
            @{ Name='bridge';      Path='D:\mods\genshin-fsr-bridge\Dx11FsrBridge.dll';            DelayMs=300 },
            @{ Name='optiscaler';  Path='D:\mods\OptiScaler\OptiScaler.dll';                       DelayMs=600 },
            @{ Name='plugin';      Path='D:\mods\FufuPlugin\FufuLauncher.UnlockerIsland.dll';      DelayMs=0   }
        )

.NOTES
    Verification boundary: this script is syntax-checked and parameter-checked
    only. The pattern (ordered CreateRemoteThread + LoadLibraryW, external FG
    provider first) was exercised on a local machine; see
    docs/F6-EXTERNAL-INJECT-20261214.md for the chain and the recorded evidence.
    It does not start, stop or reconfigure the launcher.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$GameExe,
    [Parameter(Mandatory)][hashtable[]]$Entries,
    [ValidateRange(0, 60000)][int]$StartupGraceMs = 120,
    [ValidateRange(1, 10)][int]$RetryCount = 3,
    [ValidateRange(0, 5000)][int]$RetryDelayMs = 250,
    [string]$WorkingDirectory,
    [string]$LogPath
)

$ErrorActionPreference = 'Stop'

# ---------- preconditions ----------
$principal = [Security.Principal.WindowsPrincipal]::new([Security.Principal.WindowsIdentity]::GetCurrent())
if (!$principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'Run this script from an already elevated PowerShell session; no game action was requested.'
}
if (![IO.Path]::IsPathFullyQualified($GameExe) -or !(Test-Path -LiteralPath $GameExe -PathType Leaf)) {
    throw 'GameExe must identify an existing absolute executable path.'
}
if (!$PSBoundParameters.ContainsKey('WorkingDirectory') -or [string]::IsNullOrWhiteSpace($WorkingDirectory)) {
    $WorkingDirectory = Split-Path -LiteralPath $GameExe -Parent
}
if (![IO.Path]::IsPathFullyQualified($WorkingDirectory) -or !(Test-Path -LiteralPath $WorkingDirectory -PathType Container)) {
    throw 'WorkingDirectory must identify an existing absolute directory.'
}
if ($Entries.Count -eq 0) {
    throw 'Entries must contain at least one entry.'
}

# Normalise and validate every entry before anything is launched: a missing
# required DLL must fail here, not half way through a started process.
$plan = @()
for ($i = 0; $i -lt $Entries.Count; $i++) {
    $raw = $Entries[$i]
    if ($null -eq $raw -or $raw -isnot [hashtable]) {
        throw "Entries[$i] must be a hashtable with Name and Path."
    }
    $name = [string]$raw['Name']
    $path = [string]$raw['Path']
    if ([string]::IsNullOrWhiteSpace($name)) { throw "Entries[$i] has no Name." }
    if (![IO.Path]::IsPathFullyQualified($path)) { throw "Entries[$i] ('$name') Path must be absolute." }

    $required = $true
    if ($raw.ContainsKey('Required') -and $null -ne $raw['Required']) { $required = [bool]$raw['Required'] }
    $delayMs = 0
    if ($raw.ContainsKey('DelayMs') -and $null -ne $raw['DelayMs']) {
        $delayMs = [int]$raw['DelayMs']
        if ($delayMs -lt 0 -or $delayMs -gt 60000) { throw "Entries[$i] ('$name') DelayMs must be 0-60000." }
    }

    $exists = Test-Path -LiteralPath $path -PathType Leaf
    if (!$exists -and $required) { throw "Entries[$i] ('$name') does not exist: $path" }
    if (!$exists) { Write-Warning "Entries[$i] ('$name') is optional and missing; it will be skipped: $path" }

    $plan += [pscustomobject]@{
        Index    = $i
        Name     = $name
        Path     = $path
        DelayMs  = $delayMs
        Required = $required
        Exists   = $exists
    }
}

# ---------- logging ----------
if ([string]::IsNullOrWhiteSpace($LogPath)) {
    $stamp = [DateTime]::UtcNow.ToString('yyyyMMddTHHmmssZ')
    $LogPath = Join-Path ([IO.Path]::GetTempPath()) ("f6-inject-chain-$stamp\inject-chain.log")
}
$logDirectory = Split-Path -LiteralPath $LogPath -Parent
if (!(Test-Path -LiteralPath $logDirectory -PathType Container)) {
    [void][IO.Directory]::CreateDirectory($logDirectory)
}
$logFile = [IO.File]::Open($LogPath, [IO.FileMode]::Append, [IO.FileAccess]::Write, [IO.FileShare]::Read)
$logWriter = [IO.StreamWriter]::new($logFile, [Text.UTF8Encoding]::new($false))
$logWriter.AutoFlush = $true

function Write-ChainLog {
    param([string]$Message)
    $line = '{0}  {1}' -f ([DateTime]::Now.ToString('HH:mm:ss.fff')), $Message
    $logWriter.WriteLine($line)
    Write-Host $line
}

Write-ChainLog "=== external inject chain ==="
Write-ChainLog "game     = $GameExe"
Write-ChainLog "workdir  = $WorkingDirectory"
Write-ChainLog "entries  = $($plan.Count)"
foreach ($item in $plan) {
    Write-ChainLog ('  [{0}] {1,-14} delay={2,4} required={3,-5} {4}' -f $item.Index, $item.Name, $item.DelayMs, $item.Required, $item.Path)
}

# ---------- injector ----------
if (-not ('F6ExternalInjectChain' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;

public static class F6ExternalInjectChain
{
    [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr OpenProcess(uint access, bool inherit, int pid);
    [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr VirtualAllocEx(IntPtr process, IntPtr address, UIntPtr size, uint type, uint protect);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool WriteProcessMemory(IntPtr process, IntPtr address, byte[] buffer, UIntPtr size, out UIntPtr written);
    [DllImport("kernel32.dll", CharSet = CharSet.Ansi, SetLastError = true)] static extern IntPtr GetProcAddress(IntPtr module, string name);
    [DllImport("kernel32.dll", CharSet = CharSet.Ansi, SetLastError = true)] static extern IntPtr GetModuleHandle(string name);
    [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr CreateRemoteThread(IntPtr process, IntPtr attributes, UIntPtr stackSize, IntPtr start, IntPtr parameter, uint flags, out uint threadId);
    [DllImport("kernel32.dll", SetLastError = true)] static extern uint WaitForSingleObject(IntPtr handle, uint milliseconds);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool GetExitCodeThread(IntPtr thread, out uint exitCode);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool CloseHandle(IntPtr handle);

    public static string Inject(int pid, string dll)
    {
        IntPtr process = OpenProcess(0x1F0FFF, false, pid);
        if (process == IntPtr.Zero) return "OpenProcess=" + Marshal.GetLastWin32Error();

        try
        {
            byte[] path = Encoding.Unicode.GetBytes(dll);
            int size = path.Length + 2;
            IntPtr remote = VirtualAllocEx(process, IntPtr.Zero, (UIntPtr)size, 0x3000, 0x04);
            if (remote == IntPtr.Zero) return "VirtualAllocEx=" + Marshal.GetLastWin32Error();

            UIntPtr written;
            if (!WriteProcessMemory(process, remote, path, (UIntPtr)size, out written)) return "WriteProcessMemory=" + Marshal.GetLastWin32Error();

            IntPtr loadLibrary = GetProcAddress(GetModuleHandle("kernel32.dll"), "LoadLibraryW");
            if (loadLibrary == IntPtr.Zero) return "GetProcAddress=null";

            uint threadId;
            IntPtr thread = CreateRemoteThread(process, IntPtr.Zero, UIntPtr.Zero, loadLibrary, remote, 0, out threadId);
            if (thread == IntPtr.Zero) return "CreateRemoteThread=" + Marshal.GetLastWin32Error();

            try
            {
                uint wait = WaitForSingleObject(thread, 15000);
                if (wait != 0) return "timeout";
                uint exitCode;
                GetExitCodeThread(thread, out exitCode);
                return exitCode == 0 ? "LoadLibraryW=null" : "OK";
            }
            finally
            {
                CloseHandle(thread);
            }
        }
        finally
        {
            CloseHandle(process);
        }
    }
}
'@
}

# ---------- start + inject ----------
$startInfo = [Diagnostics.ProcessStartInfo]::new()
$startInfo.FileName = $GameExe
$startInfo.WorkingDirectory = $WorkingDirectory
$startInfo.UseShellExecute = $false

$process = [Diagnostics.Process]::Start($startInfo)
Write-ChainLog "pid      = $($process.Id)"
Start-Sleep -Milliseconds $StartupGraceMs

$failed = @()
foreach ($item in $plan) {
    if (!$item.Exists) {
        Write-ChainLog ('inject {0,-14} = SKIPPED (optional, file missing)' -f $item.Name)
        continue
    }

    $result = ''
    for ($attempt = 1; $attempt -le $RetryCount; $attempt++) {
        try {
            $result = [F6ExternalInjectChain]::Inject($process.Id, $item.Path)
        }
        catch {
            $result = 'exception=' + $_.Exception.Message
        }
        if ($result -eq 'OK') { break }
        if ($attempt -lt $RetryCount) { Start-Sleep -Milliseconds $RetryDelayMs }
    }

    Write-ChainLog ('inject {0,-14} = {1}' -f $item.Name, $result)
    if ($result -ne 'OK') { $failed += $item.Name }
    if ($item.DelayMs -gt 0) { Start-Sleep -Milliseconds $item.DelayMs }
}

$logWriter.Dispose()

if ($failed.Count -gt 0) {
    Write-Warning ("injection failed: " + ($failed -join ', '))
    Write-Warning "log: $LogPath"
    exit 3
}

Write-Host "=== ALL INJECTED ==="
Write-Host "log: $LogPath"
exit 0
