#!/bin/sh
# 在 K3 的独立会话中验证 LXQt 能识别合成器并启动桌面和面板。
set -eu
module=$(realpath "${1:-out/k3-pointer.so}")
script=${2:-deploy.sh}
work=$(mktemp -d)
trap 'rm -f "$work/labwc"; rmdir "$work"' EXIT
sed -n "/<<'LABWC'/,/^LABWC$/p" "$script" | sed '1d;$d' > "$work/labwc"
chmod 755 "$work/labwc"

timeout 30 bwrap --unshare-all --die-with-parent --clearenv \
    --ro-bind /usr /usr --ro-bind /etc /etc --symlink usr/bin /bin --symlink usr/lib /lib \
    --proc /proc --dev /dev --tmpfs /tmp --tmpfs /run --tmpfs /home --tmpfs /usr/local \
    --perms 0700 --dir /run/test \
    --ro-bind "$module" /usr/local/lib/k3-remote/k3-pointer.so \
    --ro-bind "$work/labwc" /test/bin/labwc \
    --tmpfs /etc/xdg/autostart \
    --ro-bind /etc/xdg/autostart/lxqt-desktop.desktop /etc/xdg/autostart/lxqt-desktop.desktop \
    --ro-bind /etc/xdg/autostart/lxqt-panel.desktop /etc/xdg/autostart/lxqt-panel.desktop \
    --setenv PATH /test/bin:/usr/bin:/usr/sbin --setenv USER "$(id -un)" \
    --setenv HOME /home/test --setenv XDG_RUNTIME_DIR /run/test \
    --setenv XDG_SESSION_TYPE wayland --setenv LANG C.UTF-8 \
    --setenv WLR_BACKENDS headless --setenv WLR_RENDERER pixman \
    --setenv WLR_LIBINPUT_NO_DEVICES 1 --setenv WLR_HEADLESS_OUTPUTS 1 \
    --chdir /tmp /usr/bin/dbus-run-session -- /bin/sh -eu <<'CHECK'
mkdir -p "$HOME/.config/labwc" "$HOME/.config/lxqt"
touch "$HOME/.config/labwc/autostart" "$HOME/.config/labwc/shutdown"
cp /usr/share/lxqt/wayland/labwc/rc.xml "$HOME/.config/labwc/"
echo WLR_NO_HARDWARE_CURSORS=0 > "$HOME/.config/labwc/environment"
printf '[General]\ncompositor=labwc\n' > "$HOME/.config/lxqt/session.conf"
LD_PRELOAD=libm.so.6 startlxqtwayland &
pid=$!
for i in $(seq 1 100); do
    if pgrep -x pcmanfm-qt >/dev/null && pgrep -x lxqt-panel >/dev/null; then break; fi
    sleep .1
done
test "$(readlink /proc/$pid/exe)" = /usr/bin/labwc
test "$(pgrep -u "$USER" -x labwc)" = "$pid"
test "$(pidof labwc)" = "$pid"
test -S "$XDG_RUNTIME_DIR/k3-remote.pointer-$pid"
# 面板在屏幕配置变化后主动退出，由同一个 lwrespawn 重新拉起。
wait_panel() {
    for i in $(seq 1 80); do
        panel=$(busctl --user list --no-legend |
            awk '$1 == "org.kde.StatusNotifierWatcher" && $3 == "lxqt-panel" {print $2}')
        if [ -n "$panel" ] && [ "$panel" != "$1" ] &&
                [ "$(pgrep -P "$supervisor" -x lxqt-panel)" = "$panel" ]; then
            printf 'lwrespawn %s → lxqt-panel %s\n' "$supervisor" "$panel"
            return 0
        fi
        sleep .1
    done
    echo "等待 lwrespawn $supervisor 重新启动 LXQt 面板超时" >&2
    return 1
}
supervisor=$(pgrep -f '/lwrespawn lxqt-panel$')
wait_panel ''
export WAYLAND_DISPLAY=wayland-0
wlr-randr --output HEADLESS-1 --scale 2
wait_panel "$panel"
wlr-randr --output HEADLESS-1 --custom-mode 1920x1080@60Hz
wait_panel "$panel"
for app in lxqt-session pcmanfm-qt lxqt-panel; do
    child=$(pgrep -x "$app")
    if grep -q 'k3-pointer.so' "/proc/$child/maps"; then exit 1; fi
    tr '\000' '\n' < "/proc/$child/environ" | grep -qx 'LD_PRELOAD=libm.so.6'
    printf '%s %s\n' "$app" "$child"
done
CHECK
