<#
.SYNOPSIS
Compiles l4nc_a2dp.sys directly with MSVC + WDK 10.0.26100.0 + KMDF 1.33.
Works on Visual Studio 2022 & 2026 without needing MSBuild WDK toolset shims.
#>
param(
    [switch]$WithoutLibLdac
)

$ErrorActionPreference = "Stop"

$driverDir = Resolve-Path (Join-Path $PSScriptRoot "..\driver")
$sharedInc = Resolve-Path (Join-Path $PSScriptRoot "..\shared\include")
$outDir    = Join-Path $driverDir "x64\Release\l4nc_a2dp"
$objDir    = Join-Path $driverDir "x64\Release\obj"
Remove-Item -Recurse -Force $objDir -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force -Path $outDir, $objDir | Out-Null

$wdkRoot   = "C:\Program Files (x86)\Windows Kits\10"
$wdkVer    = "10.0.26100.0"
$kmdfVer   = "1.33"

$incKm     = "$wdkRoot\Include\$wdkVer\km"
$incShared = "$wdkRoot\Include\$wdkVer\shared"
$incKmdf   = "$wdkRoot\Include\wdf\kmdf\$kmdfVer"
$libKm     = "$wdkRoot\Lib\$wdkVer\km\x64"
$libKmdf   = "$wdkRoot\Lib\wdf\kmdf\x64\$kmdfVer"

$vcvars = "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"

$sources = @(
    "`"$driverDir\src\driver.c`"",
    "`"$driverDir\src\bth_l2cap.c`"",
    "`"$driverDir\src\avdtp.c`"",
    "`"$driverDir\src\codec_ldac.c`"",
    "`"$driverDir\src\audio_wavert.cpp`""
)

$extraDefs = ""
$extraIncs = ""
if (-not $WithoutLibLdac) {
    $extraDefs = "/DL4NC_WITH_LIBLDAC /D_32BIT_FIXED_POINT"
    $extraIncs = "/I`"$driverDir\src\km_shims`" /I`"$driverDir\third_party\libldac\inc`" /I`"$driverDir\third_party\libldac\src`""
    $sources += "`"$driverDir\src\ldac_km_runtime.c`""
    $sources += "`"$driverDir\third_party\libldac\src\ldaclib.c`""
    $sources += "`"$driverDir\third_party\libldac\src\ldacBT.c`""
}

$srcList = $sources -join " "
$clCmd = "cl.exe /nologo /c /kernel /GS- /W3 /wd4244 /wd4267 /wd4100 /wd4305 /O2 /D_AMD64_ /DAMD64 /DNTDDI_VERSION=0x0A00000C /D_WIN32_WINNT=0x0A00 $extraDefs " +
         "$extraIncs /I`"$incKm`" /I`"$incShared`" /I`"$incKmdf`" /I`"$sharedInc`" " +
         "/Fo`"$objDir\\`" $srcList"

$linkCmd = "link.exe /nologo /DRIVER /KERNEL /SUBSYSTEM:NATIVE /MACHINE:X64 /OPT:REF /OPT:ICF " +
           "/INTEGRITYCHECK /ENTRY:FxDriverEntry /NODEFAULTLIB " +
           "/LIBPATH:`"$libKm`" /LIBPATH:`"$libKmdf`" " +
           "/OUT:`"$outDir\l4nc_a2dp.sys`" `"$objDir\*.obj`" " +
           "WdfDriverEntry.lib WdfLdr.lib portcls.lib ksguid.lib stdunk.lib ntoskrnl.lib hal.lib BufferOverflowFastFailK.lib"

Write-Host "=== Compiling l4nc_a2dp.sys (KMDF $kmdfVer / WDK $wdkVer) ===" -ForegroundColor Cyan
cmd /c "`"$vcvars`" && $clCmd && $linkCmd"
if ($LASTEXITCODE -ne 0) {
    throw "Driver build failed with exit code $LASTEXITCODE"
}

Copy-Item (Join-Path $driverDir "l4nc_a2dp.inf") (Join-Path $outDir "l4nc_a2dp.inf") -Force
Write-Host "SUCCESS: Built $outDir\l4nc_a2dp.sys" -ForegroundColor Green
