param([string]$Board = 'k3')
$ErrorActionPreference = 'Stop'

foreach ($file in 'output.py', 'capture.py') {
    scp "$PSScriptRoot/server/$file" "${Board}:./k3-remote/.$file.new"
    if ($LASTEXITCODE) { throw "上传 $file 失败" }
}

$setup = @'
set -eu
cd "$HOME/k3-remote"
trap 'rm -f .output.py.new .capture.py.new' EXIT
case "$(uname -r) $(uname -v)" in
    "6.18.3-generic #1.0.11.4 "*) ;;
    *) echo "当前内核与 VKMS 构建版本不匹配" >&2; exit 1 ;;
esac
test -c /dev/dri/card2
test -x /usr/bin/lxqt-session
dir=/usr/local/lib/k3-remote
unit=/etc/systemd/system/k3-vkms.service
envfile="$HOME/.config/labwc/environment.d/90-k3-remote.env"
if [ -e "$envfile" ] || [ -L "$envfile" ]; then
    test "$(readlink "$envfile")" = "$dir/labwc.env" || { echo "$envfile 已被占用" >&2; exit 1; }
fi
sudo -n install -d -m 755 "$dir" "$dir/session"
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
mv -f .output.py.new output.py
mv -f .capture.py.new capture.py
sudo -n tee "$dir/session/lxqt-session" >/dev/null <<'SESSION'
#!/bin/sh
export PATH="${PATH#/usr/local/lib/k3-remote/session:}"
if [ -f "$XDG_RUNTIME_DIR/k3-remote.mode" ]; then
    timeout -k 1 6 python3 "$HOME/k3-remote/output.py" session ||
        echo "K3 远程桌面未能确认显示模式，继续启动 LXQt" >&2
fi
exec /usr/bin/lxqt-session "$@"
SESSION
sudo -n chmod 755 "$dir/session/lxqt-session"
sudo -n tee "$dir/labwc.env" >/dev/null <<'ENV'
PATH=/usr/local/lib/k3-remote/session:$PATH
ENV
mkdir -p "$(dirname "$envfile")"
if [ ! -L "$envfile" ]; then ln -s "$dir/labwc.env" "$envfile"; fi
'@
$setup.Replace("`r", '') | ssh $Board 'tr -d "\r" | sh -s'
if ($LASTEXITCODE) { throw '部署 VKMS 开机服务或 LXQt 登录脚本失败' }
Write-Host '已部署 VKMS 开机服务和 LXQt 登录脚本。登录脚本在下次登录时生效，首次安装内核模块后请重启板子。'
