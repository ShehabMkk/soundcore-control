<#
.SYNOPSIS
Fetches Sony's open-source AOSP libldac encoder (Apache 2.0) into driver/third_party/libldac.
#>
$ErrorActionPreference = "Stop"
$target = Join-Path $PSScriptRoot "..\driver\third_party\libldac"

if (Test-Path $target) {
    Write-Host "libldac already present at $target" -ForegroundColor Green
    exit 0
}

New-Item -ItemType Directory -Force -Path (Split-Path $target) | Out-Null
Write-Host "Cloning AOSP libldac (Apache 2.0)..." -ForegroundColor Cyan
git clone --depth 1 https://android.googlesource.com/platform/external/libldac $target
Write-Host "libldac cloned to $target" -ForegroundColor Green
Write-Host "Tip: Add L4NC_WITH_LIBLDAC to PreprocessorDefinitions in l4nc_a2dp.vcxproj to link libldac." -ForegroundColor Yellow
