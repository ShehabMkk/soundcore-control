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

$ErrorActionPreference = "Continue"

# Self-elevate with UAC if not already running as Administrator
$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    $argStr = "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`" -Action $Action"
    Start-Process powershell.exe -Verb RunAs -ArgumentList $argStr
    exit 0
}

try {
    $driverDir = $PSScriptRoot
    $infPath   = Join-Path $driverDir "l4nc_a2dp.inf"
    $cerPath   = Join-Path $driverDir "l4nc_test.cer"
    $sysDir    = if (Test-Path "$env:WINDIR\Sysnative\pnputil.exe") { "$env:WINDIR\Sysnative" } else { "$env:WINDIR\System32" }
    $pnputil   = Join-Path $sysDir "pnputil.exe"
    $bcdedit   = Join-Path $sysDir "bcdedit.exe"

    Write-Host "=================================================" -ForegroundColor Cyan
    Write-Host "  Soundcore Control - LDAC A2DP Driver ($Action)" -ForegroundColor Cyan
    Write-Host "=================================================" -ForegroundColor Cyan
    Write-Host "Package folder: $driverDir`n" -ForegroundColor DarkGray

    if ($Action -eq "Uninstall") {
        Write-Host "Removing l4nc_a2dp driver packages..." -ForegroundColor Yellow
        $lines = & $pnputil /enum-drivers
        $currentOem = $null
        $removed = 0
        foreach ($line in $lines) {
            if ($line -match "Published Name\s*:\s*(oem\d+\.inf)") {
                $currentOem = $Matches[1]
            } elseif ($line -match "Original Name\s*:\s*l4nc_a2dp\.inf" -and $currentOem) {
                Write-Host "Deleting $currentOem..." -ForegroundColor Yellow
                & $pnputil /delete-driver $currentOem /uninstall /force
                $removed++
                $currentOem = $null
            }
        }
        if ($removed -eq 0) {
            Write-Host "No l4nc_a2dp driver package was installed." -ForegroundColor Yellow
        } else {
            Write-Host "`nLDAC driver uninstalled. Windows will use its default Bluetooth audio driver." -ForegroundColor Green
        }
    } else {
        if (-not (Test-Path $infPath)) {
            throw "Driver INF not found at: $infPath"
        }

        # 1. Check / enable Windows Test Signing Mode
        Write-Host "[1/3] Checking Windows Test Signing Mode..." -ForegroundColor Cyan
        $bcd = (& $bcdedit /enum "{current}" 2>&1) | Out-String
        $needsReboot = $false
        if ($bcd -notmatch "testsigning\s+Yes") {
            Write-Host "Enabling Test Signing Mode (required for community-built kernel drivers)..." -ForegroundColor Yellow
            $bcdOut = (& $bcdedit /set testsigning on 2>&1) | Out-String
            Write-Host $bcdOut
            if ($LASTEXITCODE -ne 0) {
                Write-Host "WARNING: Could not enable Test Signing Mode automatically." -ForegroundColor Red
                Write-Host "This usually means Secure Boot is enabled in your BIOS/UEFI." -ForegroundColor Yellow
                Write-Host "To load a test-signed kernel driver, disable Secure Boot in BIOS, then run this installer again." -ForegroundColor Yellow
                throw "Secure Boot blocked Test Signing Mode. Use Method 1 (USB Bluetooth Dongle) to keep Secure Boot ON."
            } else {
                $needsReboot = $true
            }
        } else {
            Write-Host "Test Signing Mode is already ENABLED." -ForegroundColor Green
        }

        # 2. Trust bundled test-signing certificate
        if (Test-Path $cerPath) {
            Write-Host "`n[2/3] Trusting driver test-signing certificate..." -ForegroundColor Cyan
            Import-Certificate -FilePath $cerPath -CertStoreLocation "Cert:\LocalMachine\Root" | Out-Null
            Import-Certificate -FilePath $cerPath -CertStoreLocation "Cert:\LocalMachine\TrustedPublisher" | Out-Null
            Write-Host "Certificate trusted in LocalMachine\Root & TrustedPublisher." -ForegroundColor Green
        } else {
            Write-Host "`n[2/3] Certificate file not found at $cerPath (skipping)." -ForegroundColor Yellow
        }

        # 3. Install driver package via pnputil
        Write-Host "`n[3/3] Installing l4nc_a2dp.inf via pnputil..." -ForegroundColor Cyan
        & $pnputil /add-driver $infPath /install
        $pnpCode = $LASTEXITCODE
        Write-Host "pnputil exit code: $pnpCode" -ForegroundColor DarkGray

        if ($pnpCode -eq 0 -or $pnpCode -eq 259 -or $pnpCode -eq 3010) {
            if ($needsReboot -or $pnpCode -eq 3010) {
                Write-Host "`nDriver staged successfully! Please RESTART Windows once to activate it." -ForegroundColor Yellow
            } else {
                Write-Host "`nSoundcore LDAC A2DP Driver installed successfully!" -ForegroundColor Green
            }
        } else {
            Write-Host "`npnputil reported an error (code $pnpCode). See output above." -ForegroundColor Red
        }
    }
} catch {
    Write-Host "`nERROR: $($_.Exception.Message)" -ForegroundColor Red
} finally {
    Write-Host ""
    Read-Host "Press Enter to close this window"
}
