#!/bin/sh
# Live-syncing supervisor wrapper for rc.local.
# Automatically tracks MMI Wi-Fi hotspot changes (SSID/Channel/IP/MAC/Passphrase) in RAM.
H=${H:-/mnt/app/root/hooks}
export H
CONFIG=${MHI2Q_CP_CONFIG:-$H/wireless_carplay.env}
[ -r "$CONFIG" ] || {
    echo "[wireless-dio] missing configuration: $CONFIG" >&2
    exit 78
}
. "$CONFIG" || exit 78
[ -r "$H/wireless_wifi_sync.sh" ] && . "$H/wireless_wifi_sync.sh"

# On cold boot, wait up to 40s for uap0 / uaputl.cfg to appear (0s if already up)
_wait=${MHI2Q_CP_WIFI_WAIT:-40}
_w=0
while [ ! -r "${MHI2Q_UAPUTL_CFG:-/tmp/uaputl.cfg}" ] && [ "$_w" -lt "$_wait" ]; do
    sleep 2
    _w=$((_w + 2))
done

if [ "${MHI2Q_CP_RECEIVER:-}" = stock210 ]; then
    IPL_CONFIG_DIR=${IPL_CONFIG_DIR:-/etc/eso/production}
    IPL_CONFIG_DIR_DIO_MANAGER=${IPL_CONFIG_DIR_DIO_MANAGER:-$IPL_CONFIG_DIR}
    LD_LIBRARY_PATH=${LD_LIBRARY_PATH:-/mnt/app/root/lib-target:/eso/lib:/mnt/app/usr/lib:/mnt/app/armle/lib:/mnt/app/armle/lib/dll:/mnt/app/armle/usr/lib}
    export IPL_CONFIG_DIR IPL_CONFIG_DIR_DIO_MANAGER LD_LIBRARY_PATH
    [ -r "$IPL_CONFIG_DIR/framework.json" ] &&
    [ -r "$IPL_CONFIG_DIR_DIO_MANAGER/dio_manager.json" ] || {
        echo '[wireless-dio] factory framework/DIO configuration unavailable' >&2
        exit 78
    }
fi

_poll=${MHI2Q_CP_WIFI_POLL:-15}
while :; do
    [ -f "$H/disable_wireless" ] && exit 0
    if command -v sync_live_wifi >/dev/null 2>&1; then
        sync_live_wifi
        LAST_SIG="$WIFI_SIG"
        echo "[wireless-dio] starting (SSID=${MHI2Q_CP_SSID:-<empty>} CH=${MHI2Q_CP_CHANNEL} IP=${MHI2Q_CP_IP_ADDRESS})"
    else
        LAST_SIG=""
    fi

    if [ "${MHI2Q_CP_RECEIVER:-}" = stock210 ]; then
        "$H/wireless_runtime" "$H/wireless_dio_supervisor_bin" &
    else
        "$H/wireless_dio_supervisor_bin" &
    fi
    CHILD=$!

    while kill -0 "$CHILD" 2>/dev/null; do
        sleep "$_poll"
        if [ -f "$H/disable_wireless" ]; then
            kill "$CHILD" 2>/dev/null || true
            wait "$CHILD" 2>/dev/null || true
            exit 0
        fi
        if command -v sync_live_wifi >/dev/null 2>&1; then
            sync_live_wifi
            if [ "$WIFI_SIG" != "$LAST_SIG" ]; then
                echo "[wireless-dio] Wi-Fi settings changed (SSID=${MHI2Q_CP_SSID:-<empty>} CH=${MHI2Q_CP_CHANNEL} IP=${MHI2Q_CP_IP_ADDRESS}); restarting supervisor"
                kill "$CHILD" 2>/dev/null || true
                _k=0
                while kill -0 "$CHILD" 2>/dev/null && [ "$_k" -lt 5 ]; do
                    sleep 1
                    _k=$((_k + 1))
                done
                kill -9 "$CHILD" 2>/dev/null || true
                break
            fi
        fi
    done
    wait "$CHILD" 2>/dev/null || true
    sleep 3
done
