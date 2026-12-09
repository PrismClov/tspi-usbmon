#!/bin/sh
# Run from the extracted RK3566 Buildroot release archive.
set -eu
case "${1:-}" in
    --check|--install) action=$1 ;;
    *) echo "Usage: $0 --check | --install" >&2; exit 2 ;;
esac
cd "$(dirname "$0")"
sha256sum -c SHA256SUMS
[ "$(id -u)" = 0 ] || { echo "Run as root on the board" >&2; exit 1; }
[ "$(uname -m)" = aarch64 ] || { echo "Expected an AArch64 board" >&2; exit 1; }
for path in /etc/init.d/S50usbdevice /sys/kernel/config/usb_gadget/rockchip/functions/ffs.adb \
    /dev/dri/card0 /dev/rga /dev/mpp_service; do
    [ -e "$path" ] || { echo "Missing Buildroot display or USB dependency: $path" >&2; exit 1; }
done
/lib/ld-linux-aarch64.so.1 --list ./rootfs/usr/bin/tspi-usbmon >/dev/null
if [ "$action" = --install ]; then
    exec 8>/run/tspi-usbmon-install.lock
    flock -n 8 || { echo "Another installation is running" >&2; exit 1; }
fi

files='usr/bin/tspi-usbmon usr/bin/tspi-video-codec usr/bin/tspi-usbdisplay-watchdog
etc/init.d/S51usbdisplay etc/init.d/S52usbdisplay-watchdog etc/tspi-usbmon.conf
usr/share/tspi-usbmon/splash.jpg'
clip=usr/share/tspi-usbmon/boot-clover.h264
boot=etc/init.d/S22tspi-boot
player=usr/bin/tspi-boot-player
if [ -f "rootfs/$clip" ] || [ -f "rootfs/$boot" ] || [ -f "rootfs/$player" ]; then
    [ -f "rootfs/$clip" ] && [ -x "rootfs/$boot" ] && [ -x "rootfs/$player" ] ||
        { echo "Incomplete boot animation package" >&2; exit 1; }
    files="$files $clip $boot $player"
fi
helper=usr/bin/usbdevice
guard='[ -f /tmp/tspi-usbdisplay-managed ] && exit 0'
if [ -f "/$helper" ] && ! grep -Fqx "$guard" "/$helper"; then
    IFS= read -r interpreter < "/$helper"
    case "$interpreter" in
        '#!/bin/sh'|'#! /bin/sh') files="$files $helper" ;;
        *) echo "Adapt the USB hotplug guard to /$helper before installing" >&2; exit 1 ;;
    esac
fi
[ "$action" = --install ] || { echo "Board and package checks passed"; exit 0; }

backup=$(mktemp -d /root/tspi-usbmon-backup.XXXXXX)
echo "Backup: $backup"
replaced=
# Stage on the destination filesystem so a running daemon can keep its old inode.
# A failed install restores the files already committed.
finish() {
    result=$?
    trap - EXIT HUP INT TERM
    set +e
    if [ "$result" -ne 0 ]; then
        for rel in $replaced; do
            stage="/${rel%/*}/.${rel##*/}.tspi-new.$$"
            if [ -f "$backup/$rel" ]; then
                cp -p "$backup/$rel" "$stage" && mv -f "$stage" "/$rel"
            else
                rm -f "/$rel"
            fi
        done
        echo "Installation interrupted. Previous files are saved in $backup" >&2
    fi
    for rel in $files; do rm -f "/${rel%/*}/.${rel##*/}.tspi-new.$$"; done
    exit "$result"
}
trap finish EXIT
trap 'exit 1' HUP INT TERM

for rel in $files; do
    stage="/${rel%/*}/.${rel##*/}.tspi-new.$$"
    mkdir -p "/${rel%/*}" "$backup/${rel%/*}"
    if [ -e "/$rel" ]; then
        cp -p "/$rel" "$backup/$rel"
    else
        printf '%s\n' "$rel" >> "$backup/added-files"
    fi
    if [ "$rel" = "$helper" ]; then
        cp -p "/$rel" "$stage"
        {
            IFS= read -r interpreter
            printf '%s\n' "$interpreter" '# Composite display owns gadget reconfiguration.' "$guard"
            cat
        } < "/$rel" > "$stage"
    else
        cp -p "rootfs/$rel" "$stage"
    fi
done
for rel in $files; do
    replaced="$rel $replaced"
    mv -f "/${rel%/*}/.${rel##*/}.tspi-new.$$" "/$rel"
done
sync
echo "Installed. Reboot the board to start the new display service."
