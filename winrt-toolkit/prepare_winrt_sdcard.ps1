<#
.SYNOPSIS
    Prepares a GPT microSD card (or VHDX) with Windows 8.1 RT (ARM32) for
    Samsung Galaxy Tab A 8.0 with S Pen (SM-P350 / gt5note8wifi / APQ8016).

.DESCRIPTION
    1. Applies a user-supplied Windows 8.1 RT ARM32 WIM (install.wim or boot.wim).
    2. Injects Qualcomm MSM8916/APQ8016 HAL extensions (HalExtQCTimer.dll,
       HalExtQCWdogTimer.dll) and optional drivers from -DriversDir.
    3. Installs UEFI ARM32 boot files (\EFI\Boot\bootarm.efi + BCD) with
       testsigning, nointegritychecks, bootlog, sos, and UP/SMP entries.
    4. Copies SM_P350Diag.efi onto the ESP for pre-flight hardware verification.

.EXAMPLE
    .\prepare_winrt_sdcard.ps1 -EspDrive S: -WinDrive W: -WimPath .\install.wim -WimIndex 1 -HalDir .\hal_ext -DriversDir .\drivers -DiagEfi ..\out\SM_P350Diag.efi
#>

[CmdletBinding()]
param(
    [Parameter(Mandatory=$true)]
    [ValidatePattern("^[A-Za-z]:$")]
    [string]$EspDrive,

    [Parameter(Mandatory=$true)]
    [ValidatePattern("^[A-Za-z]:$")]
    [string]$WinDrive,

    [Parameter(Mandatory=$true)]
    [string]$WimPath,

    [int]$WimIndex = 1,

    [string]$HalDir = "",

    [string]$DriversDir = "",

    [string]$DiagEfi = "",

    [switch]$EnableSerialDebug
)

$ErrorActionPreference = "Stop"

if (-not (Test-Path $WimPath)) {
    throw "WIM file not found: $WimPath"
}

Write-Host "==> [1/5] Applying ARM32 Windows image ($WimPath index $WimIndex) to $WinDrive\" -ForegroundColor Cyan
& dism.exe /Apply-Image /ImageFile:"$WimPath" /Index:$WimIndex /ApplyDir:"$WinDrive\"
if ($LASTEXITCODE -ne 0) { throw "DISM Apply-Image failed with code $LASTEXITCODE" }

Write-Host "==> [2/5] Injecting Qualcomm APQ8016/MSM8916 HAL extensions" -ForegroundColor Cyan
if ($HalDir -and (Test-Path $HalDir)) {
    $requiredHals = @("HalExtQCTimer.dll", "HalExtQCWdogTimer.dll")
    foreach ($hal in $requiredHals) {
        $src = Join-Path $HalDir $hal
        if (Test-Path $src) {
            Copy-Item -Force $src (Join-Path "$WinDrive\Windows\System32" $hal)
            Write-Host "  [+] Injected $hal -> $WinDrive\Windows\System32\" -ForegroundColor Green
        } else {
            Write-Warning "  [!] Missing $hal in $HalDir (Windows 8.1 RT HAL init may bugcheck 0x5C without it)"
        }
    }
    # Copy any additional HalExtQC*.dll files found
    Get-ChildItem -Path $HalDir -Filter "HalExt*.dll" | ForEach-Object {
        $dst = Join-Path "$WinDrive\Windows\System32" $_.Name
        if (-not (Test-Path $dst)) {
            Copy-Item -Force $_.FullName $dst
            Write-Host "  [+] Injected extra HAL extension $($_.Name)" -ForegroundColor Green
        }
    }
} else {
    Write-Warning "No -HalDir supplied. Remember to place HalExtQCTimer.dll & HalExtQCWdogTimer.dll into $WinDrive\Windows\System32."
}

Write-Host "==> [3/5] Injecting optional ARM32 drivers ($DriversDir)" -ForegroundColor Cyan
if ($DriversDir -and (Test-Path $DriversDir)) {
    & dism.exe /Image:"$WinDrive\" /Add-Driver /Driver:"$DriversDir" /Recurse /ForceUnsigned
    if ($LASTEXITCODE -ne 0) {
        Write-Warning "DISM Add-Driver returned $LASTEXITCODE (some unsigned/non-ARM INFs may have been skipped)."
    }
} else {
    Write-Host "  [-] No extra driver folder specified (using inbox BasicDisplay/sdbus/USB)."
}

Write-Host "==> [4/5] Installing UEFI ARM32 Boot Manager & configuring BCD on $EspDrive" -ForegroundColor Cyan
& bcdboot.exe "$WinDrive\Windows" /s $EspDrive /f UEFI
if ($LASTEXITCODE -ne 0) { throw "bcdboot failed with code $LASTEXITCODE" }

# Ensure default removable fallback path \EFI\Boot\bootarm.efi exists
$efiBootDir = Join-Path $EspDrive "EFI\Boot"
$msBootMgr  = Join-Path $EspDrive "EFI\Microsoft\Boot\bootmgfw.efi"
$fallback   = Join-Path $efiBootDir "bootarm.efi"
New-Item -ItemType Directory -Force -Path $efiBootDir | Out-Null
if ((Test-Path $msBootMgr) -and -not (Test-Path $fallback)) {
    Copy-Item -Force $msBootMgr $fallback
}

$bcdPath = Join-Path $EspDrive "EFI\Microsoft\Boot\BCD"
Write-Host "  Configuring BCD store: $bcdPath"

# Relax code-signing and enable verbose boot diagnostics for SM-P350 bring-up
$bcdCmds = @(
    @("/store", $bcdPath, "/set", "{bootmgr}", "nointegritychecks", "on"),
    @("/store", $bcdPath, "/set", "{bootmgr}", "testsigning", "on"),
    @("/store", $bcdPath, "/set", "{bootmgr}", "displaybootmenu", "yes"),
    @("/store", $bcdPath, "/set", "{bootmgr}", "timeout", "5"),
    @("/store", $bcdPath, "/set", "{default}", "description", "Windows 8.1 RT (SM-P350 Bring-Up UP / 1-Core)"),
    @("/store", $bcdPath, "/set", "{default}", "testsigning", "on"),
    @("/store", $bcdPath, "/set", "{default}", "nointegritychecks", "on"),
    @("/store", $bcdPath, "/set", "{default}", "onecpu", "on"),
    @("/store", $bcdPath, "/set", "{default}", "bootstatuspolicy", "IgnoreAllFailures"),
    @("/store", $bcdPath, "/set", "{default}", "recoveryenabled", "No"),
    @("/store", $bcdPath, "/set", "{default}", "sos", "on"),
    @("/store", $bcdPath, "/set", "{default}", "bootlog", "yes")
)

if ($EnableSerialDebug) {
    $bcdCmds += @(
        @("/store", $bcdPath, "/set", "{default}", "debug", "on"),
        @("/store", $bcdPath, "/set", "{default}", "bootdebug", "on"),
        @("/store", $bcdPath, "/dbgsettings", "serial", "debugport:1", "baudrate:115200")
    )
}

foreach ($c in $bcdCmds) {
    & bcdedit.exe @c | Out-Null
    if ($LASTEXITCODE -ne 0) {
        Write-Warning "bcdedit $($c -join ' ') exited with $LASTEXITCODE"
    }
}

# Create a second boot menu entry for 4-core SMP testing (when booting uefi-sm-p350-smp-*.img)
$copyOut = (& bcdedit.exe /store $bcdPath /copy "{default}" /d "Windows 8.1 RT (SM-P350 4-Core SMP)") -join " "
if ($copyOut -match "\{[0-9a-fA-F\-]+\}") {
    $smpGuid = $Matches[0]
    & bcdedit.exe /store $bcdPath /deletevalue $smpGuid onecpu | Out-Null
    Write-Host "  [+] Added 4-core SMP boot entry: $smpGuid" -ForegroundColor Green
} else {
    Write-Warning "Could not create secondary SMP BCD entry: $copyOut"
}

Write-Host "==> [5/5] Staging SM_P350Diag.efi and UEFI Shell startup.nsh on $EspDrive" -ForegroundColor Cyan
if ($DiagEfi -and (Test-Path $DiagEfi)) {
    Copy-Item -Force $DiagEfi (Join-Path $EspDrive "SM_P350Diag.efi")
}

$startupNsh = @"
@echo -off
echo ===================================================================
echo  SM-P350 (gt5note8wifi / APQ8016) Windows 8.1 RT UEFI Startup
echo ===================================================================
if exist fs0:\SM_P350Diag.efi then
  fs0:\SM_P350Diag.efi
endif
echo.
echo Launching Windows Boot Manager in 3 seconds (press ESC to drop to Shell)...
stall 3000000
if exist fs0:\EFI\Microsoft\Boot\bootmgfw.efi then
  fs0:\EFI\Microsoft\Boot\bootmgfw.efi
endif
if exist fs0:\EFI\Boot\bootarm.efi then
  fs0:\EFI\Boot\bootarm.efi
endif
"@
Set-Content -Path (Join-Path $EspDrive "startup.nsh") -Value $startupNsh -Encoding ASCII

Write-Host "`nDone! Safely eject the microSD card and boot uefi-sm-p350-up-debug.img via lk2nd fastboot." -ForegroundColor Green
