<#
.SYNOPSIS
1-click elevated WinUSB binder for external USB Bluetooth dongles (Secure Boot stays ON).
Uses Microsoft's built-in signed winusb.sys — no Zadig or WDK needed on the target PC.
#>
param(
    [ValidateSet("Install", "Uninstall")]
    [string]$Action = "Install"
)

$ErrorActionPreference = "Continue"

$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    $argStr = "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`" -Action $Action"
    Start-Process powershell.exe -Verb RunAs -ArgumentList $argStr
    exit 0
}

try {
    $dir     = $PSScriptRoot
    $infPath = Join-Path $dir "soundcore_winusb_dongle.inf"
    $cerPath = Join-Path $dir "l4nc_test.cer"
    $sysDir  = if (Test-Path "$env:WINDIR\Sysnative\pnputil.exe") { "$env:WINDIR\Sysnative" } else { "$env:WINDIR\System32" }
    $pnputil = Join-Path $sysDir "pnputil.exe"

    Write-Host "=====================================================" -ForegroundColor Cyan
    Write-Host "  Soundcore Control - USB Dongle WinUSB Setup ($Action)" -ForegroundColor Cyan
    Write-Host "=====================================================" -ForegroundColor Cyan
    Write-Host "Secure Boot stays ON (uses Microsoft signed winusb.sys).`n" -ForegroundColor Green

    if ($Action -eq "Uninstall") {
        Write-Host "Restoring default Windows Bluetooth driver for USB dongle..." -ForegroundColor Yellow
        $lines = & $pnputil /enum-drivers
        $currentOem = $null
        $removed = 0
        foreach ($line in $lines) {
            if ($line -match "Published Name\s*:\s*(oem\d+\.inf)") {
                $currentOem = $Matches[1]
            } elseif ($line -match "Original Name\s*:\s*soundcore_winusb_dongle\.inf" -and $currentOem) {
                Write-Host "Removing $currentOem..." -ForegroundColor Yellow
                & $pnputil /delete-driver $currentOem /uninstall /force
                $removed++
                $currentOem = $null
            }
        }
        if ($removed -eq 0) {
            Write-Host "No Soundcore WinUSB dongle driver was installed." -ForegroundColor Yellow
        } else {
            Write-Host "`nRestored! Unplug and replug your USB dongle if needed." -ForegroundColor Green
        }
    } else {
        if (-not (Test-Path $infPath)) {
            throw "WinUSB INF not found at: $infPath"
        }

        if (Test-Path $cerPath) {
            Write-Host "[1/2] Trusting INF signing certificate..." -ForegroundColor Cyan
            Import-Certificate -FilePath $cerPath -CertStoreLocation "Cert:\LocalMachine\Root" | Out-Null
            Import-Certificate -FilePath $cerPath -CertStoreLocation "Cert:\LocalMachine\TrustedPublisher" | Out-Null
            Write-Host "Certificate trusted." -ForegroundColor Green
        }

        Write-Host "`n[2/2] Binding supported USB Bluetooth dongle to Microsoft WinUSB..." -ForegroundColor Cyan
        & $pnputil /add-driver $infPath /install
        $code = $LASTEXITCODE
        Write-Host "pnputil exit code: $code" -ForegroundColor DarkGray

        if ($code -eq 0 -or $code -eq 259) {
            Write-Host "`nSUCCESS! Your USB Bluetooth dongle is now ready for LDAC with Secure Boot ON!" -ForegroundColor Green
            Write-Host "Open Soundcore Control -> Settings -> Click 'Check dongle' then 'Start LDAC'." -ForegroundColor Cyan
        } else {
            Write-Host "`npnputil returned code $code. Make sure your USB Bluetooth dongle is plugged in." -ForegroundColor Yellow
        }
    }
} catch {
    Write-Host "`nERROR: $($_.Exception.Message)" -ForegroundColor Red
} finally {
    Write-Host ""
    Read-Host "Press Enter to close this window"
}
