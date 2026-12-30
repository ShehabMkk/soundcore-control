<#
.SYNOPSIS
Creates and trusts a local test-signing certificate for l4nc_a2dp.sys.
Run this script from an Administrator PowerShell window.
#>
$ErrorActionPreference = "Stop"

$certSubject = "CN=Shehab Audio Labs Test Signing"
$certDir = Join-Path $PSScriptRoot "..\driver\certs"
New-Item -ItemType Directory -Force -Path $certDir | Out-Null
$cerPath = Join-Path $certDir "l4nc_test.cer"

Write-Host "[1/3] Creating self-signed Code Signing certificate..." -ForegroundColor Cyan
$cert = New-SelfSignedCertificate `
    -Type CodeSigningCert `
    -Subject $certSubject `
    -KeyUsage DigitalSignature `
    -KeyAlgorithm RSA `
    -KeyLength 2048 `
    -CertStoreLocation "Cert:\LocalMachine\My" `
    -NotAfter (Get-Date).AddYears(5)

Export-Certificate -Cert $cert -FilePath $cerPath -Force | Out-Null

Write-Host "[2/3] Trusting certificate in Root & TrustedPublisher stores..." -ForegroundColor Cyan
Import-Certificate -FilePath $cerPath -CertStoreLocation "Cert:\LocalMachine\Root" | Out-Null
Import-Certificate -FilePath $cerPath -CertStoreLocation "Cert:\LocalMachine\TrustedPublisher" | Out-Null

Write-Host "[3/3] Checking Windows Test Signing Mode..." -ForegroundColor Cyan
$bcd = bcdedit /enum "{current}" | Out-String
if ($bcd -notmatch "testsigning\s+Yes") {
    Write-Warning "Test Signing Mode is OFF. Run: bcdedit /set testsigning on  (then reboot once)."
} else {
    Write-Host "Test Signing Mode is already ENABLED." -ForegroundColor Green
}

Write-Host "Done! Thumbprint: $($cert.Thumbprint)" -ForegroundColor Green
