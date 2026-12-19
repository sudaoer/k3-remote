#!/bin/sh
set -eu
case "$(uname -r) $(uname -v)" in
    "6.18.3-generic #1.0.11.4 "*) ;;
    *) echo "当前内核与 VKMS 构建版本不匹配" >&2; exit 1 ;;
esac
if [ ! -d /sys/module/vkms ]; then
    if [ ! -d /sys/module/drm_shmem_helper ]; then
        sudo -n insmod ./drm_shmem_helper.ko
    fi
    sudo -n insmod ./vkms.ko
    udevadm settle --timeout=5
fi
for output in /sys/devices/faux/vkms/drm/card*/card*-Virtual-1; do
    if [ -d "$output" ]; then exit 0; fi
done
echo "未找到 VKMS 的 Virtual-1 接口" >&2
exit 1
