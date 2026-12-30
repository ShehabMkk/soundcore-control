<#
.SYNOPSIS
Elevated Windows installer/uninstaller for the Soundcore LDAC A2DP kernel driver (l4nc_a2dp.sys).
Bundled inside Soundcore Control Setup.exe so users can optionally install or remove the driver
with a standard Windows UAC prompt — no WDK required on the target PC.
#>
param(
    [ValidateSet("Install", "Uninstall")]
    [string]$Action = "Install"
)

$ErrorActionPreference = "Stop"

# Self-elevate with UAC if not already running as Administrator
$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Start-Process powershell.exe -Verb RunAs -ArgumentList @(
        "-NoProfile", "-ExecutionPolicy", "Bypass",
        "-File", "`"$PSCommandPath`"", "-Action", $Action
    )
    exit 0
}

$driverDir = $PSScriptRoot
$infPath   = Join-Path $driverDir "l4nc_a2dp.inf"
$cerPath   = Join-Path $driverDir "l4nc_test.cer"

Write-Host "=============================================" -ForegroundColor Cyan
Write-Host "  Soundcore Control - LDAC A2DP Driver ($Action)" -ForegroundColor Cyan
Write-Host "=============================================" -ForegroundColor Cyan

if ($Action -eq "Uninstall") {
    Write-Host "Removing l4nc_a2dp driver packages..." -ForegroundColor Yellow
    $lines = pnputil /enum-drivers
    $currentOem = $null
    foreach ($line in $lines) {
        if ($line -match "Published Name\s*:\s*(oem\d+\.inf)") {
            $currentOem = $Matches[1]
        } elseif ($line -match "Original Name\s*:\s*l4nc_a2dp\.inf" -and $currentOem) {
            Write-Host "Deleting $currentOem..." -ForegroundColor Yellow
            pnputil /delete-driver $currentOem /uninstall /force
            $currentOem = $null
        }
    }
    Write-Host "`nLDAC driver uninstalled. Windows will use its default Bluetooth audio driver." -ForegroundColor Green
    Read-Host "Press Enter to close"
    exit 0
}

if (-not (Test-Path $infPath)) {
    Write-Error "Driver package not found at $infPath"
    Read-Host "Press Enter to close"
    exit 1
}

# 1. Check / enable Windows Test Signing Mode (required for community-built kernel drivers)
$bcd = (bcdedit /enum "{current}" 2>&1) | Out-String
$needsReboot = $false
if ($bcd -notmatch "testsigning\s+Yes") {
    Write-Host "[1/3] Enabling Windows Test Signing Mode (required for custom kernel drivers)..." -ForegroundColor Yellow
    bcdedit /set testsigning on
    if ($LASTEXITCODE -ne 0) {
        Write-Warning "Could not enable Test Signing Mode (Secure Boot may be enabled in BIOS)."
        Write-Warning "Disable Secure Boot in BIOS/UEFI or run 'bcdedit /set testsigning on' manually."
        Read-Host "Press Enter to close"
        exit 1
    }
    $needsReboot = $true
} else {
    Write-Host "[1/3] Windows Test Signing Mode is already enabled." -ForegroundColor Green
}

# 2. Trust bundled test-signing certificate if present
if (Test-Path $cerPath) {
    Write-Host "[2/3] Trusting driver test-signing certificate..." -ForegroundColor Cyan
    Import-Certificate -FilePath $cerPath -CertStoreLocation "Cert:\LocalMachine\Root" | Out-Null
    Import-Certificate -FilePath $cerPath -CertStoreLocation "Cert:\LocalMachine\TrustedPublisher" | Out-Null
} else {
    Write-Host "[2/3] No test certificate bundled; proceeding with pnputil..." -ForegroundColor Yellow
}

# 3. Stage & install the driver package via pnputil
Write-Host "[3/3] Installing l4nc_a2dp.inf via pnputil..." -ForegroundColor Cyan
pnputil /add-driver "`"$infPath`"" /install

if ($needsReboot) {
    Write-Host "`nDriver staged! Please RESTART Windows once to activate Test Signing Mode and load the LDAC driver." -ForegroundColor Yellow
} else {
    Write-Host "`nSoundcore LDAC A2DP Driver installed!" -ForegroundColor Green
}

Read-Host "Press Enter to close"
