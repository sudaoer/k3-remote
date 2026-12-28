param(
    [string]$Board = 'k3',
    [switch]$Test,
    [string]$Resolution = '1280x720',
    [string]$Fps = '30',
    [ValidateSet('h264', 'h265', 'hevc', 'vp8', 'vp9', 'mjpeg')]
    [string]$Codec = 'h264',
    [switch]$Wan,
    [int]$TargetKbps = 0,
    [int]$MaxKbps = 0,
    [switch]$Udp
)
$ErrorActionPreference = 'Stop'
if ($Resolution -notmatch '\A([1-9][0-9]{2,3})x([1-9][0-9]{2,3})\z') {
    throw '分辨率请使用 宽x高 格式，例如 1366x768。'
}
$width = [int]$Matches[1]
$height = [int]$Matches[2]
if ($width -lt 360 -or $width -gt 4096 -or $width % 2 -or
    $height -lt 360 -or $height -gt 4096 -or $height % 2) {
    throw '宽和高都必须是 360～4096 的偶数。'
}
if ($Codec -eq 'vp8' -and ($width -gt 2048 -or $height -gt 2048)) {
    throw 'VP8 的宽和高都不能超过 2048。'
}
$pixels = $width * $height
if ($pixels -lt 640 * 360 -or $pixels -gt 4096 * 2160) {
    throw '单帧像素数必须在 640×360 到 4096×2160 之间。'
}
$maxFps = [Math]::Min(240, [int][Math]::Floor(4096 * 2160 * 60 / $pixels))
if ($Fps -notmatch '\A[1-9][0-9]{0,2}\z' -or [int]$Fps -gt $maxFps) {
    throw "$Resolution 下的帧率必须是 1～$maxFps 的整数。"
}
if (!$Wan -and ($TargetKbps -or $MaxKbps)) { throw '设置码率时请指定 -Wan。' }
if ($Udp -and (!$Wan -or $Codec -notin 'h264', 'h265', 'hevc')) { throw 'UDP 音视频纠错需要 -Wan 并选择 H.264 或 H.265。' }
if ($Wan -and $Codec -eq 'mjpeg') { throw '广域网模式不支持 MJPEG，请选择其他编码。' }
foreach ($kbps in $TargetKbps, $MaxKbps) {
    if ($kbps -and ($kbps -lt 128 -or $kbps -gt 200000)) { throw '码率请填 0 或 128～200000 的整数。' }
}
if ($MaxKbps -and $TargetKbps -gt $MaxKbps) { throw '目标码率不能超过上限。' }
$address = (ssh -G $Board | Select-String '^hostname (.+)$').Matches[0].Groups[1].Value
if ($address -notmatch '^\d+\.\d+\.\d+\.\d+$') { throw '请在 SSH 配置中指定板端 IPv4 地址。' }
$start = 'cd ~/k3-remote && sh load-vkms.sh && sudo -n systemd-run --collect --unit=k3-remote '
# 使 PipeWire 用户会话在启动用的 SSH 连接退出后仍随串流服务存活。
$start += '-p PAMName=k3-remote -E XDG_SESSION_CLASS=background '
$start += '-p KillMode=mixed -p TimeoutStopSec=12s -p OpenFile=/dev/uinput:keyboard -p OpenFile=/dev/uinput:mouse -p User="$(id -un)" -p SupplementaryGroups=video -p WorkingDirectory="$PWD" "$PWD/k3-remote" ' + $address
$start += " $($Resolution.ToLowerInvariant()) $Fps $($Codec.ToLowerInvariant())"
if ($Wan) {
    $transport = if ($Udp) { 'udp' } else { 'wan' }
    $start += " $transport $TargetKbps $MaxKbps"
}
$start += ' && { for i in $(seq 1 50); do ss -H4ltn "sport = :5733" | grep -q LISTEN && break; sleep 0.1; done; }'
ssh $Board $start
if ($LASTEXITCODE) { throw '启动失败，请检查板端部署和服务状态。' }
try {
    $options = @()
    if ($Test) {
        Start-Sleep -Seconds 3
        $options += '--test'
    }
    & "$PSScriptRoot/client/K3Remote.exe" $address @options | Out-Host
    $result = $LASTEXITCODE
} finally {
    if (!$Wan) {
        ssh $Board 'sudo -n systemctl stop k3-remote'
        if ($LASTEXITCODE) { Write-Warning '请在板端检查 k3-remote 服务是否已停止。' }
    }
}
exit $result

