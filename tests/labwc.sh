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
sleep 1
for app in lxqt-session pcmanfm-qt lxqt-panel; do
    child=$(pgrep -x "$app")
    if grep -q 'k3-pointer.so' "/proc/$child/maps"; then exit 1; fi
    tr '\000' '\n' < "/proc/$child/environ" | grep -qx 'LD_PRELOAD=libm.so.6'
    printf '%s %s\n' "$app" "$child"
done
CHECK
