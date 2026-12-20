param([string]$Board = 'k3')
$ErrorActionPreference = 'Stop'

$remove = @'
set -eu
dir=/usr/local/lib/k3-remote
unit=/etc/systemd/system/k3-vkms.service
if test -f "$unit"; then
    sudo -n systemctl disable --now k3-vkms.service
    sudo -n rm -f "$unit"
    sudo -n systemctl daemon-reload
fi
sudo -n rm -f "$dir/drm_shmem_helper.ko" "$dir/vkms.ko" "$dir/load-vkms.sh"
if test -d "$dir"; then sudo -n rmdir --ignore-fail-on-non-empty "$dir"; fi
'@
$remove.Replace("`r", '') | ssh $Board 'tr -d "\r" | sh -s'
if ($LASTEXITCODE) { throw '卸载 VKMS 开机服务失败' }
Write-Host '已卸载 VKMS 开机服务。当前内核模块保留至重启。'
