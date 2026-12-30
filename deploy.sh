#!/bin/sh
set -eu

app="$HOME/k3-remote"
dir=/usr/local/lib/k3-remote
unit=/etc/systemd/system/k3-vkms.service
envfile="$HOME/.config/labwc/environment.d/90-k3-remote.env"
launcher="$HOME/.local/bin/labwc"
greeter=/etc/sddm.conf.d/zz-k3-remote.conf
programs="k3-remote k3-drm k3-venc"
modules="drm_shmem_helper.ko vkms.ko load-vkms.sh"
scripts="output.py capture.py audio.py"
devices=WLR_DRM_DEVICES=/dev/dri/card1:/dev/dri/card2:/dev/dri/card3
gpu=WLR_WL_DRM_DEVICE=/dev/dri/card1
cursor=WLR_NO_HARDWARE_CURSORS=0
legacy_cursor=WLR_NO_HARDWARE_CURSORS=1
sddm="[General]
GreeterEnvironment=QT_WAYLAND_SHELL_INTEGRATION=xdg-shell, QT_DISABLE_SHADER_DISK_CACHE=1, WLR_LIBINPUT_NO_DEVICES=1, $devices, $gpu"

is_legacy_greeter() {
    [ -f "$greeter" ] && [ ! -L "$greeter" ] && {
        printf '# K3-Remote\n%s, %s\n' "$sddm" "$legacy_cursor" | cmp -s - "$greeter" ||
        printf '%s, %s\n' "$sddm" "$legacy_cursor" | cmp -s - "$greeter"
    }
}

greeter_config() {
    printf '# K3-Remote\n%s, %s\n' "$sddm" "$cursor"
}

is_k3_greeter() {
    is_legacy_greeter && return 0
    [ -f "$greeter" ] && [ ! -L "$greeter" ] && greeter_config | cmp -s - "$greeter"
}

has_server() {
    [ -f "$app/k3-remote" ] && [ -f "$app/k3-drm" ] && [ -f "$app/k3-venc" ]
}

is_legacy_pointer() {
    [ -f "$1" ] && [ ! -L "$1" ] && LC_ALL=C grep -aFq '%s/k3-remote.pointer-%d' "$1"
}

remove_legacy_pointer() {
    # 只删除旧版部署脚本生成的两种 labwc 启动脚本。
    if [ -f "$dir/labwc" ] && [ ! -L "$dir/labwc" ]; then
        case "$(sha256sum < "$dir/labwc")" in
            eb4f0e08432d956f95c2e6535017cb82027ae6463c64e66a02da68c4d9e5650f*|\
            49f34ea3c1cdc648367fe16e6443f8dfa2463059830cc7058d24fe89f916604e*)
                sudo -n rm -f "$dir/labwc" ;;
        esac
    fi
    if [ ! -e "$dir/labwc" ] && [ ! -L "$dir/labwc" ] && [ "$(readlink "$launcher")" = "$dir/labwc" ]; then
        rm -f "$launcher"
    fi
    if is_legacy_pointer "$dir/k3-pointer.so"; then sudo -n rm -f "$dir/k3-pointer.so"; fi
    if is_legacy_pointer "$app/k3-pointer.so"; then rm -f "$app/k3-pointer.so"; fi
}

remove_legacy_environment() {
    file="$HOME/.config/labwc/environment"
    [ -f "$file" ] && [ ! -L "$file" ] || return 0
    # 旧版在 LXQt 模板中插入设备列表，并取消另外两行的注释。
    settings=$(grep -E '^(WLR_DRM_DEVICES|WLR_WL_DRM_DEVICE|WLR_NO_HARDWARE_CURSORS)=' "$file" || :)
    [ "$settings" = "$(printf '%s\n' "$devices" "$gpu" "$legacy_cursor")" ] || return 0
    sed -i -e '/^WLR_DRM_DEVICES=/d' -e '/^WLR_WL_DRM_DEVICE=/s/^/# /' \
        -e '/^WLR_NO_HARDWARE_CURSORS=/s/^/# /' "$file"
}

if [ "$1" = install ]; then
    case "$2" in
        */*) exit 1 ;;
        .k3-remote.??????????) ;;
        *) exit 1 ;;
    esac
    stage="$HOME/$2"
    test -d "$stage" && test ! -L "$stage" || exit 1
    trap '(cd "$stage" && rm -f $programs $modules $scripts k3_cursor.py); rmdir "$stage"' EXIT
fi

if [ ! -L "$app/k3_cursor.py" ] && { [ ! -e "$app/k3_cursor.py" ] ||
        head -n 1 "$app/k3_cursor.py" | tr -d '\r' | grep -Fxq '# K3-Remote'; }; then
    scripts="$scripts k3_cursor.py"
elif [ "$1" = install ]; then
    echo "$app/k3_cursor.py 已被占用" >&2
    exit 1
fi

for path in "$dir" "$dir/session" "$dir/session/lxqt-session" "$dir/labwc.env" "$unit" "$app"; do
    if [ -L "$path" ]; then echo "$path 是符号链接，操作已停止" >&2; exit 1; fi
done
if [ -f "$unit" ] && ! grep -Fxq "WorkingDirectory=$dir" "$unit"; then
    echo "$unit 已被占用" >&2
    exit 1
fi
if [ "$1" = uninstall ]; then
    if systemctl is-active --quiet k3-remote.service; then
        sudo -n systemctl stop k3-remote.service
    fi
    if [ -f "$unit" ]; then
        sudo -n systemctl disable --now k3-vkms.service
        sudo -n rm -f "$unit"
        sudo -n systemctl daemon-reload
    fi
    if [ "$(readlink "$envfile")" = "$dir/labwc.env" ]; then
        rm -f "$envfile"
    fi
    remove_legacy_pointer
    remove_legacy_environment
    if is_k3_greeter; then
        sudo -n rm -f "$greeter"
    fi
    if [ -d "$dir" ]; then
        (cd "$dir" && sudo -n rm -f labwc.env session/lxqt-session $modules)
        if [ -d "$dir/session" ]; then sudo -n rmdir --ignore-fail-on-non-empty "$dir/session"; fi
        sudo -n rmdir --ignore-fail-on-non-empty "$dir"
    fi
    if [ -d "$app" ]; then
        (
            cd "$app"
            if has_server; then
                rm -f $programs $scripts
                if [ -d __pycache__ ] && [ ! -L __pycache__ ]; then
                    rm -f __pycache__/audio.cpython-*.pyc
                    if [ ! -e k3_cursor.py ]; then rm -f __pycache__/k3_cursor.cpython-*.pyc; fi
                    rmdir --ignore-fail-on-non-empty __pycache__
                fi
            fi
            if [ -f vkms.ko ] && [ -f load-vkms.sh ]; then
                rm -f $modules
            fi
        )
        rmdir --ignore-fail-on-non-empty "$app"
    fi
    exit 0
fi

test "$1" = install
test -c /dev/dri/card2
test -x /usr/bin/lxqt-session
if [ -e "$envfile" ] || [ -L "$envfile" ]; then
    test "$(readlink "$envfile")" = "$dir/labwc.env" || { echo "$envfile 已被占用" >&2; exit 1; }
fi
if [ -e "$greeter" ] || [ -L "$greeter" ]; then
    is_k3_greeter || { echo "$greeter 已被占用" >&2; exit 1; }
fi
cd "$stage"
if ! has_server; then
    for file in $scripts; do
        if [ -e "$app/$file" ] && ! cmp -s "$file" "$app/$file"; then
            echo "$app/$file 已被占用" >&2
            exit 1
        fi
    done
fi
for file in $programs $modules $scripts; do
    if [ -L "$app/$file" ] || [ -d "$app/$file" ]; then
        echo "$app/$file 已被占用" >&2
        exit 1
    fi
    if [ ! -f "$file" ]; then
        test -f "$app/$file" || { echo "缺少 $file，请先构建板端程序和内核模块" >&2; exit 1; }
        cp "$app/$file" .
    fi
done
sh ./load-vkms.sh --check
if ! command -v wlr-randr >/dev/null || ! command -v pactl >/dev/null || ! command -v parec >/dev/null ||
   ! python3 -c 'import ctypes; ctypes.CDLL("libopus.so.0")' 2>/dev/null; then
    sudo -n apt-get update </dev/null
    sudo -n apt-get install -y --no-install-recommends --no-upgrade --no-remove wlr-randr pulseaudio-utils libopus0 </dev/null
fi
sudo -n install -d -m 755 "$dir" "$dir/session"
sudo -n install -m 644 $modules "$dir/"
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
mkdir -p "$app"
chmod 755 $programs
mv -f $programs $scripts $modules "$app/"
remove_legacy_pointer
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
printf '%s\n' "$devices" "$gpu" "$cursor" 'PATH=/usr/local/lib/k3-remote/session:$PATH' |
    sudo -n tee "$dir/labwc.env" >/dev/null
mkdir -p "$(dirname "$envfile")"
if [ ! -L "$envfile" ]; then ln -s "$dir/labwc.env" "$envfile"; fi
if [ ! -e "$greeter" ] || is_legacy_greeter; then
    sudo -n mkdir -p /etc/sddm.conf.d
    greeter_config | sudo -n tee "$greeter" >/dev/null
fi
