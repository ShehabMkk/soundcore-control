<#
.SYNOPSIS
Installs missing toolchains needed to build both the Tauri Control App (Rust)
and the Windows Kernel Driver (Windows 11 SDK + WDK).
#>
$ErrorActionPreference = "Stop"

Write-Host "=== Checking Rust (rustup) ===" -ForegroundColor Cyan
if (-not (Get-Command cargo -ErrorAction SilentlyContinue)) {
    winget install --id Rustlang.Rustup -e --source winget
} else {
    Write-Host "Rust/Cargo already installed." -ForegroundColor Green
}

Write-Host "=== Checking Windows 11 SDK & WDK ===" -ForegroundColor Cyan
$wdk = Get-ChildItem "C:\Program Files (x86)\Windows Kits\10\Include\*\km\wdf.h" -ErrorAction SilentlyContinue
if (-not $wdk) {
    Write-Host "Installing Windows 11 SDK & WDK via winget..." -ForegroundColor Yellow
    winget install --id Microsoft.WindowsSDK.10.0.26100 -e --source winget
    winget install --id Microsoft.WindowsWDK.10.0.26100 -e --source winget
    Write-Host "Also ensure 'Desktop development with C++' + 'MSVC Spectre-mitigated libs' are checked in Visual Studio Installer." -ForegroundColor Yellow
} else {
    Write-Host "WDK already installed." -ForegroundColor Green
}
