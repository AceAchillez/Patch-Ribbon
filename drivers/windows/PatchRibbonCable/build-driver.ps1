<#
.SYNOPSIS
    Builds PatchRibbonCable.sys (Windows 11 x64 PortCls/WaveRT virtual audio cable),
    validates the Universal INF, generates PatchRibbonCable.cat via Inf2Cat, and
    optionally test-signs artifacts for a Test-Signing VM.

.EXAMPLE
    .\build-driver.ps1
    Builds Release|x64 and stages clean unsigned artifacts ready for Partner Center WHQL/Attestation submission.

.EXAMPLE
    .\build-driver.ps1 -TestSign
    Builds Release|x64 and signs .sys and .cat with a local self-signed test certificate (for Test-Signing VMs ONLY).
#>
[CmdletBinding()]
param(
    [ValidateSet("Release", "Debug")]
    [string]$Configuration = "Release",

    [ValidateSet("x64")]
    [string]$Platform = "x64",

    [switch]$TestSign,

    [string]$TestCertSubject = "CN=Patch Ribbon Local Driver Test Signing",

    [string]$OutputDir = "",

    [switch]$SkipInfVerif
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$DriverDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$ProjectPath = Join-Path $DriverDir "PatchRibbonCable.vcxproj"
$InfPath = Join-Path $DriverDir "PatchRibbonCable.inf"

if ([string]::IsNullOrWhiteSpace($OutputDir)) {
    $OutputDir = Join-Path $DriverDir ("out\" + $Platform + "\" + $Configuration + "\PatchRibbonCable")
}

Write-Host "=== Patch Ribbon Virtual Audio Cable Driver Build ===" -ForegroundColor Cyan
Write-Host "Configuration : $Configuration | $Platform"
Write-Host "Project       : $ProjectPath"
Write-Host "Stage Dir     : $OutputDir"

# 1. Locate MSBuild via vswhere
$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) {
    throw "vswhere.exe not found. Install Visual Studio 2022 or Visual Studio 2022 Build Tools with C++ Desktop & Spectre-mitigated libs."
}

$msbuild = & $vswhere -latest -products * -requires Microsoft.Component.MSBuild -find "MSBuild\**\Bin\MSBuild.exe" | Select-Object -First 1
if (-not $msbuild -or -not (Test-Path $msbuild)) {
    throw "MSBuild.exe not found via vswhere. Install MSBuild in Visual Studio 2022."
}
Write-Host "MSBuild       : $msbuild"

# 2. Verify Windows Driver Kit (WDK) 10.0.26100.0
$kitsRoot = Join-Path ${env:ProgramFiles(x86)} "Windows Kits\10"
$wdkVersion = "10.0.26100.0"
$portclsHeader = Join-Path $kitsRoot "Include\$wdkVersion\km\portcls.h"
$inf2cat = Join-Path $kitsRoot "bin\$wdkVersion\x86\inf2cat.exe"
$infverif = Join-Path $kitsRoot "Tools\$wdkVersion\x64\infverif.exe"
$signtool = Join-Path $kitsRoot "bin\$wdkVersion\x64\signtool.exe"

if (-not (Test-Path $portclsHeader)) {
    Write-Host ""
    Write-Host "ERROR: Windows Driver Kit (WDK) $wdkVersion is NOT installed on this machine." -ForegroundColor Red
    Write-Host "Missing kernel header: $portclsHeader" -ForegroundColor Yellow
    Write-Host ""
    Write-Host "Install WDK $wdkVersion (matching Windows SDK $wdkVersion):" -ForegroundColor Cyan
    Write-Host "  1. winget install Microsoft.WindowsWDK.10.0.26100"
    Write-Host "     (or download from https://learn.microsoft.com/windows-hardware/drivers/download-the-wdk)"
    Write-Host "  2. In Visual Studio Installer -> Individual Components, ensure:"
    Write-Host "     - MSVC v143 - VS 2022 C++ x64/x86 Spectre-mitigated libs (Latest)"
    Write-Host "  3. Re-run: .\build-driver.ps1"
    exit 2
}

if (-not (Test-Path $inf2cat)) {
    throw "Inf2Cat.exe not found at $inf2cat. Verify WDK $wdkVersion installation."
}

Write-Host "WDK Header    : $portclsHeader"
Write-Host "Inf2Cat       : $inf2cat"

# 3. Build PatchRibbonCable.sys
Write-Host "`n[1/4] Building PatchRibbonCable.sys..." -ForegroundColor Green
& $msbuild $ProjectPath `
    /t:Build `
    /p:Configuration=$Configuration `
    /p:Platform=$Platform `
    /p:WindowsTargetPlatformVersion=$wdkVersion `
    /m /nologo /v:minimal

if ($LASTEXITCODE -ne 0) {
    throw "MSBuild failed with exit code $LASTEXITCODE."
}

$builtSys = Join-Path $DriverDir ("out\" + $Platform + "\" + $Configuration + "\PatchRibbonCable.sys")
$builtPdb = Join-Path $DriverDir ("out\" + $Platform + "\" + $Configuration + "\PatchRibbonCable.pdb")
if (-not (Test-Path $builtSys)) {
    throw "Expected compiled driver binary not found at $builtSys."
}

# 4. Stage driver package directory
Write-Host "`n[2/4] Staging driver artifacts..." -ForegroundColor Green
if (Test-Path $OutputDir) {
    Remove-Item -Path $OutputDir -Recurse -Force
}
New-Item -ItemType Directory -Path $OutputDir -Force | Out-Null

$stagedSys = Join-Path $OutputDir "PatchRibbonCable.sys"
$stagedInf = Join-Path $OutputDir "PatchRibbonCable.inf"
$stagedCat = Join-Path $OutputDir "PatchRibbonCable.cat"

Copy-Item -Path $builtSys -Destination $stagedSys -Force
Copy-Item -Path $InfPath -Destination $stagedInf -Force
if (Test-Path $builtPdb) {
    Copy-Item -Path $builtPdb -Destination (Join-Path $OutputDir "PatchRibbonCable.pdb") -Force
}

# 5. Universal INF verification (InfVerif)
if (-not $SkipInfVerif -and (Test-Path $infverif)) {
    Write-Host "`n[3/4] Running Universal INF verification (InfVerif /v /u)..." -ForegroundColor Green
    & $infverif /v /u $stagedInf
    if ($LASTEXITCODE -ne 0) {
        throw "InfVerif reported Universal INF errors (exit code $LASTEXITCODE)."
    }
} else {
    Write-Host "`n[3/4] Skipping InfVerif (not requested or tool absent)." -ForegroundColor Yellow
}

# 6. Generate catalog via Inf2Cat for Windows 11 x64 (21H2 Cobalt, 22H2/23H2 Nickel, 24H2 Germanium)
Write-Host "`n[4/4] Generating PatchRibbonCable.cat via Inf2Cat..." -ForegroundColor Green
& $inf2cat /driver:$OutputDir /os:10_CO_X64,10_NI_X64,10_GE_X64 /uselocaltime
if ($LASTEXITCODE -ne 0) {
    throw "Inf2Cat failed with exit code $LASTEXITCODE."
}
if (-not (Test-Path $stagedCat)) {
    throw "Inf2Cat succeeded but $stagedCat was not created."
}

# 7. Optional local Test-Signing (Developer VM ONLY)
if ($TestSign) {
    if (-not (Test-Path $signtool)) {
        throw "signtool.exe not found at $signtool."
    }

    Write-Host "`n[TestSign] Locating or creating local test code-signing certificate..." -ForegroundColor Yellow
    $cert = Get-ChildItem -Path Cert:\CurrentUser\My |
        Where-Object { $_.Subject -eq $TestCertSubject -and $_.HasPrivateKey } |
        Select-Object -First 1

    if (-not $cert) {
        $cert = New-SelfSignedCertificate `
            -Type CodeSigningCert `
            -Subject $TestCertSubject `
            -KeyAlgorithm RSA `
            -KeyLength 2048 `
            -HashAlgorithm SHA256 `
            -CertStoreLocation "Cert:\CurrentUser\My" `
            -NotAfter (Get-Date).AddYears(2)
        Write-Host "Created test certificate: $($cert.Thumbprint)"
    } else {
        Write-Host "Using existing test certificate: $($cert.Thumbprint)"
    }

    $cerPath = Join-Path $OutputDir "PatchRibbonCable-TestCert.cer"
    Export-Certificate -Cert $cert -FilePath $cerPath -Force | Out-Null

    & $signtool sign /v /fd SHA256 /sha1 $cert.Thumbprint $stagedSys
    if ($LASTEXITCODE -ne 0) { throw "signtool failed signing $stagedSys." }

    & $signtool sign /v /fd SHA256 /sha1 $cert.Thumbprint $stagedCat
    if ($LASTEXITCODE -ne 0) { throw "signtool failed signing $stagedCat." }

    Write-Host "`nTEST-SIGNED ARTIFACTS READY (DEV TEST-SIGNING VM ONLY):" -ForegroundColor Yellow
    Write-Host "  $stagedSys"
    Write-Host "  $stagedInf"
    Write-Host "  $stagedCat"
    Write-Host "  $cerPath"
    Write-Host ""
    Write-Host "NOTE: Stock Secure-Boot Windows 11 will REJECT test-signed kernel drivers." -ForegroundColor Yellow
    Write-Host "On a dedicated test VM (Secure Boot OFF, elevated cmd): bcdedit /set testsigning on" -ForegroundColor Yellow
} else {
    Write-Host "`nUNSIGNED DRIVER PACKAGE STAGED FOR PARTNER CENTER SUBMISSION:" -ForegroundColor Cyan
    Write-Host "  $stagedSys"
    Write-Host "  $stagedInf"
    Write-Host "  $stagedCat"
    Write-Host ""
    Write-Host "Next step: run .\package-whql.ps1 -CertThumbprint <EV_CERT_THUMBPRINT> to build and sign the Partner Center CAB." -ForegroundColor Cyan
}
