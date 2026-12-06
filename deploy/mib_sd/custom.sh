#!/bin/sh
set -u
case $0 in */*) D=${0%/*} ;; *) D=. ;; esac
D=$(cd "$D" && pwd) || exit 1

if [ ! -d /mnt/app/eso/hmi/lsd ] && [ -d /net/mmx/mnt/app/eso/hmi/lsd ]; then
    exec on -f mmx /bin/sh "$D/custom.sh" "$@"
fi

legacy_installed() {
    [ -f /mnt/app/eso/bin/apps/smartphone_integrator.carplay_wireless_stock ] ||
    [ -f /mnt/app/eso/bin/apps/btstack.carplay_stock ] ||
    [ -f /mnt/app/root/rc.local.carplay_wireless_stock ] ||
    [ -f /mnt/app/root/hooks/libcarplay_wireless_stock210.so ]
}

case ${1:-} in
    install)
        if legacy_installed; then
            echo "Legacy P5092 package detected. Select Uninstall, reboot MMI, then select Install."
            exit 1
        fi
        exec /bin/sh "$D/release/install_MoreIncredibleBash/mod/custom.sh"
        ;;
    uninstall)
        if legacy_installed; then
            if [ -f "$D/uninstall.sh" ] && [ -f "$D/base/uninstall_base.sh" ]; then
                exec /bin/sh "$D/uninstall.sh"
            fi
            echo "Legacy P5092 package detected. Use its original uninstaller."
            exit 1
        fi
        exec /bin/sh "$D/release/uninstall_MoreIncredibleBash/mod/custom.sh"
        ;;
    logging|logs)
        CP_LOG_CARD=${D%/*}
        export CP_LOG_CARD
        exec /bin/sh "$D/logging/mod/custom.sh"
        ;;
    *) echo "Usage: custom.sh install|uninstall|logging"; exit 2 ;;
esac
