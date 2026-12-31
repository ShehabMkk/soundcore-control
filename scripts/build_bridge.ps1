<#
.SYNOPSIS
Compiles soundcore-ldac-bridge.exe (User-Mode WinUSB + HCI + AVDTP 1.3 + WASAPI + Sony libldac).
Works on Windows 10/11 WITH Secure Boot ON using Microsoft's signed WinUSB driver.
#>
$ErrorActionPreference = "Stop"

$bridgeDir = Resolve-Path (Join-Path $PSScriptRoot "..\ldac-bridge")
$libldac   = Resolve-Path (Join-Path $PSScriptRoot "..\driver\third_party\libldac")
$outDir    = Join-Path $PSScriptRoot "..\release\bridge"
$objDir    = Join-Path $bridgeDir "obj"
Remove-Item -Recurse -Force $objDir -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force -Path $outDir, $objDir | Out-Null

$vcvars = "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
$sdkLib = "C:\Program Files (x86)\Windows Kits\10\Lib\10.0.26100.0"

# Minimal user-mode unistd.h shim for AOSP libldac
$shimDir = Join-Path $bridgeDir "um_shims"
New-Item -ItemType Directory -Force -Path $shimDir | Out-Null
Set-Content -Path (Join-Path $shimDir "unistd.h") -Value "#pragma once`r`n#ifndef __attribute__`r`n#define __attribute__(x)`r`n#endif"

$clCmd = "cl.exe /nologo /MD /O2 /W3 /wd4244 /wd4267 /wd4100 /wd4305 /D_32BIT_FIXED_POINT /FI`"$shimDir\unistd.h`" " +
         "/I`"$shimDir`" /I`"$bridgeDir\src`" /I`"$libldac\inc`" /I`"$libldac\src`" " +
         "/Fo`"$objDir\\`" /Fe`"$outDir\soundcore-ldac-bridge.exe`" " +
         "`"$bridgeDir\src\main.c`" `"$bridgeDir\src\usb_hci.c`" `"$bridgeDir\src\l2cap_avdtp.c`" `"$bridgeDir\src\rfcomm_tunnel.c`" `"$bridgeDir\src\wasapi_capture.cpp`" " +
         "`"$libldac\src\ldaclib.c`" `"$libldac\src\ldacBT.c`" " +
         "/link /LIBPATH:`"$sdkLib\um\x64`" /LIBPATH:`"$sdkLib\ucrt\x64`" winusb.lib setupapi.lib ole32.lib avrt.lib mmdevapi.lib ws2_32.lib"

Write-Host "=== Compiling soundcore-ldac-bridge.exe (User-Mode WinUSB + libldac) ===" -ForegroundColor Cyan
cmd /c "call `"$vcvars`" && $clCmd"
if ($LASTEXITCODE -ne 0) {
    throw "Bridge build failed with exit code $LASTEXITCODE"
}

Write-Host "SUCCESS: Built $outDir\soundcore-ldac-bridge.exe" -ForegroundColor Green
