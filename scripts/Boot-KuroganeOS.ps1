[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$KexecDir,
    [string]$RamdiskPath = "",
    [string]$AdbPath = "adb",
    [int]$SettleSec = 60,
    [int]$WaitBootSec = 45,
    [int]$AutoTestSec = 0
)

<#
.SYNOPSIS
    Boot Kurogane OS on a bootloader-locked Xperia XZs (602SO) via kexec from stock Android 8.0.
.DESCRIPTION
    Expects $KexecDir (from xperia-xzs-locked-bl-kexec) to contain:
      - su98-memory-kallsyms (temp-root helper)
      - kexec_mod.ko, kexec_mod_arm64.ko
      - kexec (static ARM64 kexec-tools binary)
      - Image (kexec kernel Image)
      - keyaki-sbm-memfix.dtb (matching DTB)
    And $RamdiskPath to point to build/ramdisk-kurogane-os.cpio.gz.
#>

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
if (-not $RamdiskPath) {
    $RamdiskPath = Join-Path $repoRoot 'build\ramdisk-kurogane-os.cpio.gz'
}
$remoteDir = '/data/local/tmp/kexec_kurogane_os'

$serial = (& $AdbPath get-serialno).Trim()
if (-not $serial) { throw 'No ADB device connected.' }

$files = @(
    @{ Name = 'root';      Local = (Join-Path $KexecDir 'su98-memory-kallsyms');  Remote = "$remoteDir/root"; Mode = '700' },
    @{ Name = 'core';      Local = (Join-Path $KexecDir 'kexec_mod.ko');          Remote = "$remoteDir/kexec_mod.ko"; Mode = '600' },
    @{ Name = 'arm64';     Local = (Join-Path $KexecDir 'kexec_mod_arm64.ko');    Remote = "$remoteDir/kexec_mod_arm64.ko"; Mode = '600' },
    @{ Name = 'kexec';     Local = (Join-Path $KexecDir 'kexec');                 Remote = "$remoteDir/kexec"; Mode = '700' },
    @{ Name = 'kernel';    Local = (Join-Path $KexecDir 'Image');                 Remote = "$remoteDir/kernel.Image"; Mode = '600' },
    @{ Name = 'dtb';       Local = (Join-Path $KexecDir 'keyaki-sbm-memfix.dtb'); Remote = "$remoteDir/matching.dtb"; Mode = '600' },
    @{ Name = 'initramfs'; Local = $RamdiskPath;                                  Remote = "$remoteDir/ramdisk.cpio.gz"; Mode = '600' }
)

foreach ($f in $files) {
    if (-not (Test-Path -LiteralPath $f.Local)) { throw "Missing artifact: $($f.Local)" }
    $h = (Get-FileHash -Algorithm SHA256 -LiteralPath $f.Local).Hash.Substring(0, 8)
    Write-Output ("ARTIFACT {0}: bytes={1} sha256={2}..." -f $f.Name, (Get-Item -LiteralPath $f.Local).Length, $h)
}

$rel = (& $AdbPath shell getprop ro.build.version.release).Trim()
$bc  = (& $AdbPath shell getprop sys.boot_completed).Trim()
$enf = (& $AdbPath shell getenforce).Trim()
Write-Output "PRE_STATE: android=$rel boot_completed=$bc selinux=$enf"
if ($rel -ne '8.0.0' -or $bc -ne '1' -or $enf -ne 'Enforcing') {
    throw 'Refusing kexec: require clean stock 8.0.0 Enforcing boot_completed=1'
}

# Cleanly shut down stock Android bcmdhd / PCIe RC0 before kexec so no stale DMA/SMMU state leaks
& $AdbPath shell 'svc wifi disable' 2>$null | Out-Null
if ($SettleSec -gt 0) {
    Write-Output "Settling ${SettleSec}s before kexec..."
    Start-Sleep -Seconds $SettleSec
}

Write-Output "Staging Kurogane OS artifacts to $remoteDir..."
& $AdbPath shell "rm -rf $remoteDir && mkdir -p $remoteDir" | Out-Null
foreach ($f in $files) {
    & $AdbPath push $f.Local $f.Remote
    & $AdbPath shell "chmod $($f.Mode) $($f.Remote)" | Out-Null
}

$script = @'
#!/system/bin/sh
set -e
sync
insmod __RDIR__/kexec_mod_arm64.ko
insmod __RDIR__/kexec_mod.ko
i=0
while [ "$i" -lt 10 ] && [ ! -c /dev/kexec ]; do
  sleep 1
  i=$((i+1))
done
test -c /dev/kexec
BASE_CMDLINE="$(cat /proc/cmdline)"
echo STEP=KEXEC_LOAD_BEGIN
__RDIR__/kexec -l -c __RDIR__/kernel.Image --initrd=__RDIR__/ramdisk.cpio.gz --dtb=__RDIR__/matching.dtb --no-checks --command-line="$BASE_CMDLINE enforcing=0 androidboot.selinux=permissive maxcpus=1 panic=5 slab_nomerge clk_ignore_unused __AUTOTEST__"
RC=$?
if [ "$RC" -ne 0 ]; then
  echo STEP=KEXEC_LOAD_FAIL rc=$RC
  exit 1
fi
echo STEP=KEXEC_LOAD_OK
for c in 1 2 3; do echo 0 > /sys/devices/system/cpu/cpu$c/online 2>/dev/null; done
echo "ONLINE=$(cat /sys/devices/system/cpu/online)"
# Prime external SD card runtime-active so pm8994_l13/l21 stay powered into Kurogane OS
if [ -b /dev/block/mmcblk1 ]; then
  dd if=/dev/block/mmcblk1 of=/dev/null bs=4096 count=1 2>/dev/null || true
  echo "SD_PRIME_OK"
fi
sync
sleep 1
echo STEP=KEXEC_EXEC_BEGIN
__RDIR__/kexec -e --no-ifdown
'@
$autoFlag = if ($AutoTestSec -gt 0) { "kurogane_autotest=$AutoTestSec" } else { "" }
$script = $script.Replace('__RDIR__', $remoteDir).Replace('__AUTOTEST__', $autoFlag).Replace("`r`n", "`n")
$localSh = Join-Path $env:TEMP 'kexec_kurogane_os.sh'
[System.IO.File]::WriteAllText($localSh, $script, (New-Object System.Text.UTF8Encoding($false)))
& $AdbPath push $localSh "$remoteDir/go.sh" | Out-Null
Remove-Item $localSh -Force -ErrorAction SilentlyContinue
& $AdbPath shell "chmod 700 $remoteDir/go.sh" | Out-Null
& $AdbPath shell 'svc power stayon usb; input keyevent KEYCODE_WAKEUP' | Out-Null

Write-Output '=== Executing kexec into Kurogane OS (Zero-Android Custom DAP Linux) ==='
$ErrorActionPreference = 'Continue'
& $AdbPath shell "$remoteDir/root < $remoteDir/go.sh"
Write-Output "KEXEC_SHELL_EXIT=$LASTEXITCODE"
$ErrorActionPreference = 'Stop'

Write-Output "Waiting up to ${WaitBootSec}s for Kurogane OS..."
Start-Sleep -Seconds 8
$deadline = (Get-Date).AddSeconds($WaitBootSec)
$ErrorActionPreference = 'Continue'
while ((Get-Date) -lt $deadline) {
    $st = (& $AdbPath get-state 2>&1 | Out-String).Trim()
    if ($st -eq 'device') {
        $devRel = (& $AdbPath shell getprop ro.build.version.release 2>&1 | Out-String).Trim()
        if ($devRel -eq '8.0.0') {
            Write-Output 'STOCK_RETURNED_8.0.0'
            exit 1
        }
        Write-Output 'KUROGANE_OS_ADB_CONNECTED!'
        exit 0
    }
    Start-Sleep -Seconds 2
}
Write-Output 'KUROGANE_OS_BOOT_WAIT_DONE (check physical LCD!)'
