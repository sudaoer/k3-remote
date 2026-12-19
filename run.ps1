param(
    [string]$Board = 'k3',
    [switch]$Test,
    [ValidateSet('1280x720', '1920x1080')]
    [string]$Resolution = '1280x720',
    [ValidateSet(30, 60)]
    [int]$Fps = 30,
    [switch]$Vkms = $true
)
$ErrorActionPreference = 'Stop'
$address = (ssh -G $Board | Select-String '^hostname (.+)$').Matches[0].Groups[1].Value
if ($address -notmatch '^\d+\.\d+\.\d+\.\d+$') { throw '请在 SSH 配置中指定板端 IPv4 地址。' }
$start = 'cd ~/k3-remote && '
if ($Vkms) { $start += 'sh load-vkms.sh && ' }
$start += 'sudo -n systemd-run --collect --unit=k3-remote '
if (!$Vkms) { $start += '--setenv=K3_VKMS=0 ' }
$start += '-p KillMode=mixed -p TimeoutStopSec=12s -p OpenFile=/dev/uinput:keyboard -p OpenFile=/dev/uinput:mouse -p User="$(id -un)" -p SupplementaryGroups=video -p WorkingDirectory="$PWD" "$PWD/k3-remote" ' + $address
$start += " $($Resolution.ToLowerInvariant()) $Fps"
$start += ' && { for i in $(seq 1 50); do ss -H4ltn "sport = :5733" | grep -q LISTEN && break; sleep 0.1; done; }'
ssh $Board $start
if ($LASTEXITCODE) { throw '启动失败，请检查板端部署和服务状态。' }
try {
    $options = @()
    if ($Test) {
        Start-Sleep -Seconds 3
        $options += '--test'
    }
    & "$PSScriptRoot/client/K3Remote.exe" $address @options
    $result = $LASTEXITCODE
} finally {
    ssh $Board 'sudo -n systemctl stop k3-remote'
    if ($LASTEXITCODE) { Write-Warning '请在板端检查 k3-remote 服务是否已停止。' }
}
exit $result

