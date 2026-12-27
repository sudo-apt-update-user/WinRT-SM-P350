<#
.SYNOPSIS
    Extracts Qualcomm MSM8916 / APQ8016 ARM32 HAL extensions and driver files
    from a mounted Windows Phone 8.1 (LG Lancet VW820 / Lumia 640) or
    DragonBoard 410c Windows 10 IoT Core MainOS directory.

.EXAMPLE
    .\extract_hal_drivers.ps1 -SourceMainOS M:\ -OutDir .\extracted_apq8016
#>

[CmdletBinding()]
param(
    [Parameter(Mandatory=$true)]
    [string]$SourceMainOS,

    [string]$OutDir = ".\extracted_apq8016"
)

$ErrorActionPreference = "Stop"

$halOut = Join-Path $OutDir "hal_ext"
$drvOut = Join-Path $OutDir "drivers"
New-Item -ItemType Directory -Force -Path $halOut, $drvOut | Out-Null

$sys32 = Join-Path $SourceMainOS "Windows\System32"
if (-not (Test-Path $sys32)) {
    throw "Could not find $sys32 — mount your MainOS partition/VHD first."
}

Write-Host "==> Scanning $sys32 for Qualcomm ARM32 HAL extensions..." -ForegroundColor Cyan
Get-ChildItem -Path $sys32 -Filter "HalExtQC*.dll" -ErrorAction SilentlyContinue | ForEach-Object {
    Copy-Item -Force $_.FullName (Join-Path $halOut $_.Name)
    Write-Host "  [+] Extracted HAL: $($_.Name)" -ForegroundColor Green
}

Write-Host "==> Scanning DriverStore FileRepository for APQ8016/MSM8916 packages..." -ForegroundColor Cyan
$repo = Join-Path $sys32 "DriverStore\FileRepository"
$patterns = @("*qcsdhc*", "*qcgpio*", "*qci2c*", "*qcspmi*", "*qcpep*", "*qcbam*", "*qcuart*", "*qcadreno*", "*qcdx*", "*qcusb*", "*chipidea*", "*qcpmic*")
if (Test-Path $repo) {
    foreach ($pat in $patterns) {
        Get-ChildItem -Path $repo -Directory -Filter $pat -ErrorAction SilentlyContinue | ForEach-Object {
            $dst = Join-Path $drvOut $_.Name
            Copy-Item -Recurse -Force $_.FullName $dst
            Write-Host "  [+] Extracted driver package: $($_.Name)" -ForegroundColor Green
        }
    }
}

Write-Host "`nExtraction complete -> $OutDir" -ForegroundColor Green
