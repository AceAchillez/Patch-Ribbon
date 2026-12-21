<#
.SYNOPSIS
    Packages PatchRibbonCable.sys + PatchRibbonCable.inf into a Microsoft Partner Center
    Hardware Dashboard submission CAB (.ddf + makecab) and optionally signs the CAB with
    an EV Code Signing Certificate thumbprint.

.EXAMPLE
    .\package-whql.ps1 -CertThumbprint 0123456789ABCDEF0123456789ABCDEF01234567
#>
[CmdletBinding()]
param(
    [string]$InputDir = "",

    [string]$OutputDir = "",

    [string]$CertThumbprint = "",

    [string]$TimestampUrl = "http://timestamp.digicert.com",

    [switch]$IncludeSymbols
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$DriverDir = Split-Path -Parent $MyInvocation.MyCommand.Path
if ([string]::IsNullOrWhiteSpace($InputDir)) {
    $InputDir = Join-Path $DriverDir "out\x64\Release\PatchRibbonCable"
}
if ([string]::IsNullOrWhiteSpace($OutputDir)) {
    $OutputDir = Join-Path $DriverDir "out\whql-submission"
}

$sysPath = Join-Path $InputDir "PatchRibbonCable.sys"
$infPath = Join-Path $InputDir "PatchRibbonCable.inf"
$pdbPath = Join-Path $InputDir "PatchRibbonCable.pdb"

Write-Host "=== Patch Ribbon WHQL / Attestation Submission Packager ===" -ForegroundColor Cyan
Write-Host "Input Dir  : $InputDir"
Write-Host "Output Dir : $OutputDir"

if (-not (Test-Path $sysPath)) {
    throw "PatchRibbonCable.sys not found at $sysPath. Run .\build-driver.ps1 first."
}
if (-not (Test-Path $infPath)) {
    throw "PatchRibbonCable.inf not found at $infPath. Run .\build-driver.ps1 first."
}

New-Item -ItemType Directory -Path $OutputDir -Force | Out-Null

$cabName = "PatchRibbonCable-WHQL-Submission.cab"
$ddfPath = Join-Path $OutputDir "PatchRibbonCable.ddf"
$cabPath = Join-Path $OutputDir $cabName

# Build Partner Center Hardware Dashboard DDF layout
$ddfLines = @(
    ".OPTION EXPLICIT"
    ".Set CabinetNameTemplate=$cabName"
    ".Set DiskDirectoryTemplate=$OutputDir"
    ".Set CompressionType=MSZIP"
    ".Set Cabinet=on"
    ".Set Compress=on"
    ".Set CabinetFileCountThreshold=0"
    ".Set FolderFileCountThreshold=0"
    ".Set FolderSizeThreshold=0"
    ".Set MaxCabinetSize=0"
    ".Set MaxDiskFileCount=0"
    ".Set MaxDiskSize=0"
    ".Set DestinationDir=PatchRibbonCable"
    "`"$sysPath`""
    "`"$infPath`""
)

if ($IncludeSymbols -and (Test-Path $pdbPath)) {
    $ddfLines += "`"$pdbPath`""
}

Set-Content -Path $ddfPath -Value $ddfLines -Encoding ASCII
Write-Host "`n[1/2] Generated DDF: $ddfPath" -ForegroundColor Green

$makecab = Join-Path $env:SystemRoot "System32\makecab.exe"
if (-not (Test-Path $makecab)) {
    throw "makecab.exe not found at $makecab."
}

& $makecab /F $ddfPath
if ($LASTEXITCODE -ne 0) {
    throw "makecab.exe failed with exit code $LASTEXITCODE."
}
if (-not (Test-Path $cabPath)) {
    throw "Expected submission CAB not found at $cabPath."
}
Write-Host "Created CAB: $cabPath" -ForegroundColor Green

# Optional EV certificate signing of the CAB for Partner Center upload
if (-not [string]::IsNullOrWhiteSpace($CertThumbprint)) {
    $kitsRoot = Join-Path ${env:ProgramFiles(x86)} "Windows Kits\10\bin"
    $signtool = Get-ChildItem -Path $kitsRoot -Filter "signtool.exe" -Recurse -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -like "*\x64\signtool.exe" } |
        Sort-Object FullName -Descending |
        Select-Object -First 1 -ExpandProperty FullName

    if (-not $signtool) {
        throw "signtool.exe (x64) not found under $kitsRoot."
    }

    Write-Host "`n[2/2] Signing CAB with EV certificate thumbprint $CertThumbprint..." -ForegroundColor Green
    & $signtool sign /v /fd SHA256 /sha1 $CertThumbprint /tr $TimestampUrl /td SHA256 $cabPath
    if ($LASTEXITCODE -ne 0) {
        throw "signtool sign failed with exit code $LASTEXITCODE."
    }

    & $signtool verify /pa /v $cabPath
    if ($LASTEXITCODE -ne 0) {
        throw "signtool verify failed with exit code $LASTEXITCODE."
    }
    Write-Host "EV signature verified successfully." -ForegroundColor Green
} else {
    Write-Host "`n[2/2] CAB left unsigned (pass -CertThumbprint <EV_SHA1_THUMBPRINT> to sign for Partner Center upload)." -ForegroundColor Yellow
}

Write-Host @"

=== Microsoft Partner Center Attestation / WHQL Submission Steps ===
1. Ensure the CAB is signed with your organization's EV Code Signing Certificate
   (hardware token / HSM registered to your Microsoft Partner Center Hardware account):
     .\package-whql.ps1 -CertThumbprint <EV_SHA1_THUMBPRINT>

2. Sign in to Microsoft Partner Center -> Hardware -> Drivers -> "Submit new hardware":
   - Upload: $cabPath
   - For Attestation Signing (Windows 11 x64): select Windows 11 Client x64 targets
     (21H2 / 22H2 / 23H2 / 24H2) and submit.
   - For full WHQL Logo Certification: run the Windows HLK (Hardware Lab Kit) Audio
     test suite against the virtual audio cable, package the .hlkx, sign with your EV
     certificate, and upload the signed .hlkx instead.

3. Once Microsoft completes countersigning, download the signed driver ZIP from Partner
   Center and extract the Microsoft-countersigned files into:
     drivers/PatchRibbonCable/
       - PatchRibbonCable.sys   (Microsoft-countersigned)
       - PatchRibbonCable.inf
       - PatchRibbonCable.cat   (Microsoft WHQL/Attestation catalog)

4. Verify signatures on the downloaded artifacts before bundling into the Patch Ribbon installer:
     signtool verify /kp /v drivers\PatchRibbonCable\PatchRibbonCable.sys
     signtool verify /kp /v drivers\PatchRibbonCable\PatchRibbonCable.cat
"@ -ForegroundColor Cyan
