param([string]$Board = 'k3')
$ErrorActionPreference = 'Stop'

$setup = @'
set -eu
cd "$HOME/k3-remote"
case "$(uname -r) $(uname -v)" in
    "6.18.3-generic #1.0.11.4 "*) ;;
    *) echo "当前内核与 VKMS 构建版本不匹配" >&2; exit 1 ;;
esac
test -c /dev/dri/card2
dir=/usr/local/lib/k3-remote
unit=/etc/systemd/system/k3-vkms.service
sudo -n install -d -m 755 "$dir"
sudo -n install -m 644 drm_shmem_helper.ko vkms.ko load-vkms.sh "$dir/"
sudo -n tee "$unit" >/dev/null <<'UNIT'
[Unit]
Description=K3 VKMS
Before=sddm.service

[Service]
Type=oneshot
RemainAfterExit=yes
WorkingDirectory=/usr/local/lib/k3-remote
TimeoutStartSec=20
ExecStartPre=/bin/sh -c 'until test -c /dev/dri/card2; do sleep 0.1; done'
ExecStart=/bin/sh ./load-vkms.sh
ExecStartPost=/usr/bin/test -d /sys/class/drm/card3-Virtual-1

[Install]
WantedBy=sddm.service
UNIT
sudo -n systemctl daemon-reload
sudo -n systemctl enable k3-vkms.service
sudo -n systemctl restart k3-vkms.service
systemctl is-active k3-vkms.service
'@
$setup.Replace("`r", '') | ssh $Board 'tr -d "\r" | sh -s'
if ($LASTEXITCODE) { throw '部署 VKMS 开机服务失败' }
Write-Host '已部署 VKMS 开机服务。保存工作后重启板子使登录界面生效。'
