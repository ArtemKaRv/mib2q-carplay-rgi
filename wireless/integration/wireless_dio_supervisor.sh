#!/bin/sh
# Live-syncing supervisor wrapper for rc.local.
# Automatically tracks MMI Wi-Fi hotspot changes (SSID/Channel/IP/MAC/Passphrase) in RAM.
PATH=/proc/boot:/bin:/usr/bin:/usr/sbin:/sbin:/mnt/app/armle/bin:/mnt/app/armle/usr/bin:${PATH:-}
export PATH
H=${H:-/mnt/app/root/hooks}
export H
CONFIG=${MHI2Q_CP_CONFIG:-$H/wireless_carplay.env}
[ -r "$CONFIG" ] || {
    echo "[wireless-dio] missing configuration: $CONFIG" >&2
    exit 78
}
. "$CONFIG" || exit 78
[ -r "$H/wireless_wifi_sync.sh" ] && . "$H/wireless_wifi_sync.sh"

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
# Allow wireless_runtime's full 25s graceful stop window before SIGKILL fallback
# so dio_manager/mhi2q-wireless-daemon/mdnsd are never orphaned.
_stop_wait=${MHI2Q_CP_STOP_WAIT:-30}
PID_FILE=/tmp/wireless_dio_supervisor.pid
CHILD=""

stop_child_gracefully() {
    [ -n "$CHILD" ] || return 0
    kill "$CHILD" 2>/dev/null || true
    _k=0
    while kill -0 "$CHILD" 2>/dev/null && [ "$_k" -lt "$_stop_wait" ]; do
        sleep 1
        _k=$((_k + 1))
    done
    if kill -0 "$CHILD" 2>/dev/null; then
        echo "[wireless-dio] child $CHILD did not exit after ${_stop_wait}s; sending SIGKILL" >&2
        kill -9 "$CHILD" 2>/dev/null || true
    fi
    wait "$CHILD" 2>/dev/null || true
    CHILD=""
}

cleanup_and_exit() {
    stop_child_gracefully
    rm -f "$PID_FILE"
    exit 0
}

trap 'stop_child_gracefully; rm -f "$PID_FILE"; exit 0' 1 2 15
echo "$$" > "$PID_FILE"

# On cold boot, wait up to 40s for uap0 / uaputl.cfg to appear (0s if already up)
_wait=${MHI2Q_CP_WIFI_WAIT:-40}
_w=0
while [ ! -r "${MHI2Q_UAPUTL_CFG:-/tmp/uaputl.cfg}" ] && [ "$_w" -lt "$_wait" ]; do
    [ -f "$H/disable_wireless" ] && cleanup_and_exit
    sleep 2
    _w=$((_w + 2))
done

WAIT_LOGGED=0
while :; do
    [ -f "$H/disable_wireless" ] && cleanup_and_exit
    if command -v sync_live_wifi >/dev/null 2>&1; then
        sync_live_wifi
        LAST_SIG="$WIFI_SIG"
    else
        LAST_SIG=""
    fi

    if [ -z "${MHI2Q_CP_SSID:-}" ]; then
        if [ "$WAIT_LOGGED" = "0" ]; then
            echo "[wireless-dio] waiting for non-empty MMI Wi-Fi hotspot SSID (enable hotspot in MMI settings)"
            WAIT_LOGGED=1
        fi
        sleep "$_poll"
        continue
    fi
    WAIT_LOGGED=0
    echo "[wireless-dio] starting (SSID=${MHI2Q_CP_SSID} CH=${MHI2Q_CP_CHANNEL:-} IP=${MHI2Q_CP_IP_ADDRESS:-})"

    if [ "${MHI2Q_CP_RECEIVER:-}" = stock210 ]; then
        "$H/wireless_runtime" "$H/wireless_dio_supervisor_bin" &
    else
        "$H/wireless_dio_supervisor_bin" &
    fi
    CHILD=$!

    while kill -0 "$CHILD" 2>/dev/null; do
        sleep "$_poll"
        if [ -f "$H/disable_wireless" ]; then
            cleanup_and_exit
        fi
        if command -v sync_live_wifi >/dev/null 2>&1; then
            sync_live_wifi
            if [ -n "${MHI2Q_CP_SSID:-}" ] && [ "$WIFI_SIG" != "$LAST_SIG" ]; then
                echo "[wireless-dio] Wi-Fi settings changed (SSID=${MHI2Q_CP_SSID} CH=${MHI2Q_CP_CHANNEL} IP=${MHI2Q_CP_IP_ADDRESS}); restarting supervisor"
                stop_child_gracefully
                break
            fi
        fi
    done
    if [ -n "$CHILD" ]; then
        wait "$CHILD" 2>/dev/null || true
        CHILD=""
    fi
    sleep 3
done
