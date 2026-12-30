<#
.SYNOPSIS
Builds, test-signs, and installs (or uninstalls) l4nc_a2dp.sys.
Run from an Administrator PowerShell window after WDK is installed.
#>
param(
    [ValidateSet("Install", "Uninstall", "BuildOnly")]
    [string]$Action = "Install",
    [string]$Configuration = "Release"
)

$ErrorActionPreference = "Stop"
$driverDir = Resolve-Path (Join-Path $PSScriptRoot "..\driver")
$outDir = Join-Path $driverDir "x64\$Configuration\l4nc_a2dp"
$infPath = Join-Path $outDir "l4nc_a2dp.inf"
$sysPath = Join-Path $outDir "l4nc_a2dp.sys"
$catPath = Join-Path $outDir "l4nc_a2dp.cat"

if ($Action -eq "Uninstall") {
    Write-Host "Uninstalling l4nc_a2dp driver packages..." -ForegroundColor Yellow
    $pkgs = pnputil /enum-drivers | Select-String -Context 0,3 "l4nc_a2dp.inf"
    foreach ($p in $pkgs) {
        if ($p.Context.PreContext -match "(oem\d+\.inf)" -or $p.Line -match "(oem\d+\.inf)") {
            pnputil /delete-driver $Matches[1] /uninstall /force
        }
    }
    Write-Host "Uninstall complete." -ForegroundColor Green
    exit 0
}

Write-Host "[1/4] Compiling l4nc_a2dp.sys ($Configuration|x64)..." -ForegroundColor Cyan
& (Join-Path $PSScriptRoot "build_driver.ps1")

if ($Action -eq "BuildOnly") {
    Write-Host "Build completed: $sysPath" -ForegroundColor Green
    exit 0
}

$signtool = Get-ChildItem "C:\Program Files (x86)\Windows Kits\10\bin\*\x64\signtool.exe" -ErrorAction SilentlyContinue | Select-Object -Last 1 -ExpandProperty FullName
$inf2cat = Get-ChildItem "C:\Program Files (x86)\Windows Kits\10\bin\*\x86\inf2cat.exe" -ErrorAction SilentlyContinue | Select-Object -Last 1 -ExpandProperty FullName
if (-not $signtool -or -not $inf2cat) {
    throw "WDK signtool.exe or inf2cat.exe not found. Run scripts/install_toolchains.ps1 first."
}

$cert = Get-ChildItem "Cert:\LocalMachine\My" | Where-Object { $_.Subject -like "*Shehab Audio Labs*" } | Select-Object -First 1
if (-not $cert) {
    throw "Test signing certificate not found. Run scripts/setup_dev_cert.ps1 first."
}

Write-Host "[2/4] Signing l4nc_a2dp.sys..." -ForegroundColor Cyan
& $signtool sign /v /sm /sha1 $cert.Thumbprint /fd SHA256 $sysPath

Write-Host "[3/4] Generating & signing l4nc_a2dp.cat..." -ForegroundColor Cyan
& $inf2cat /driver:$outDir /os:10_VB_X64
& $signtool sign /v /sm /sha1 $cert.Thumbprint /fd SHA256 $catPath

Write-Host "[4/4] Installing driver via pnputil..." -ForegroundColor Cyan
pnputil /add-driver $infPath /install

Write-Host "l4nc_a2dp.sys deployed successfully!" -ForegroundColor Green
