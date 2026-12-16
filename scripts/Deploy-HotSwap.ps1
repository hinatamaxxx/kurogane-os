[CmdletBinding()]
param(
    [string]$DeviceSerial = "KUROGANE01",
    [string]$DriveLetter = "F",
    [string]$VersionTag = "dev",
    [string]$AdbPath = "adb"
)

<#
.SYNOPSIS
    15-second zero-reboot hot-swap deploy of sd-bin/kurogane-ui onto a running Kurogane OS device via USB UMS.
#>

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
$binPath = Join-Path $repoRoot 'sd-bin\kurogane-ui'
if (-not (Test-Path -LiteralPath $binPath)) {
    throw "Missing binary: $binPath (run scripts/build.sh first)"
}

$dstDir = "${DriveLetter}:\kurogane-bin"

Write-Output "1. Requesting USB Mass Storage mount on $DeviceSerial..."
& $AdbPath -s $DeviceSerial shell 'ums-on'
Start-Sleep -Seconds 3

if (-not (Test-Path -LiteralPath $dstDir)) {
    New-Item -ItemType Directory -Path $dstDir -Force | Out-Null
}

Write-Output "2. Copying kurogane-ui -> $dstDir\kurogane-ui..."
Copy-Item -LiteralPath $binPath -Destination (Join-Path $dstDir 'kurogane-ui') -Force
Set-Content -LiteralPath (Join-Path $dstDir 'ver.txt') -Value $VersionTag -NoNewline

Write-Output "3. Flushing Windows FAT32 cache for ${DriveLetter}:..."
Write-VolumeCache -DriveLetter $DriveLetter
Start-Sleep -Seconds 2

Write-Output "4. Returning SD card to Kurogane OS..."
& $AdbPath -s $DeviceSerial shell 'ums-off'
Start-Sleep -Seconds 3

Write-Output "5. Verifying ver.txt on device..."
& $AdbPath -s $DeviceSerial shell 'cat /mnt/sd/kurogane-bin/ver.txt'
Write-Output ""

Write-Output "6. Hot-restarting kurogane-ui..."
& $AdbPath -s $DeviceSerial shell 'restart-ui'
Start-Sleep -Seconds 3
& $AdbPath -s $DeviceSerial shell 'cat /run/kurogane-alsa.status'
