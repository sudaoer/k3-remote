#!/bin/sh
set -eu
release=$(uname -r)
case "$release $(uname -v)" in
    "6.18.3-generic #1.0.11.4 "*|"6.18.58-generic #1.1.1.4 "*) ;;
    *) echo "不支持当前内核 $(uname -rv)" >&2; exit 1 ;;
esac
for module in ./drm_shmem_helper.ko ./vkms.ko; do
    vermagic=$(modinfo -F vermagic "$module")
    if [ "${vermagic%% *}" != "$release" ]; then
        echo "$module 与当前内核 $release 不匹配，请重新构建内核模块" >&2
        exit 1
    fi
done
if [ "${1:-}" = --check ]; then exit 0; fi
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
