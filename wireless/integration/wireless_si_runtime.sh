#!/bin/sh
# Boot-safe SI Stage-2 launcher for wireless_runtime + mhi2q-wireless-daemon.
# SI owns every media child and its watchdog; wireless_runtime manages mDNS + daemon only.
PATH=/proc/boot:/bin:/usr/bin:/usr/sbin:/sbin:/mnt/app/armle/bin:/mnt/app/armle/sbin:/mnt/app/armle/usr/bin:/mnt/app/armle/usr/sbin
export PATH
H=${H:-/mnt/app/root/hooks}
export H
unset LD_PRELOAD

[ ! -f "$H/disable_wireless" ] || exit 0

CONFIG=${MHI2Q_CP_CONFIG:-$H/wireless_carplay.env}
[ -r "$CONFIG" ] || {
    echo "[wireless-si] missing configuration: $CONFIG" >&2
    exit 78
}
. "$CONFIG" || exit 78

# Wait for MFi coprocessor I2C bus at early boot (up to 90 s).
_i2c_wait=0
while [ ! -e /dev/i2c8 ] && [ "$_i2c_wait" -lt 90 ]; do
    [ ! -f "$H/disable_wireless" ] || exit 0
    sleep 1
    _i2c_wait=$((_i2c_wait + 1))
done

# Socket buffer headroom for wireless audio relay.
sysctl -w kern.sbmax=1048576 >/dev/null 2>&1 || true

# Wait for stock uap0 AP (/tmp/uaputl.cfg + IPv4 address) and dynamically read live
# SSID / PBKDF2-verified password / channel / IP / primary MAC.
if [ -r "$H/wireless_wifi_sync.sh" ]; then
    . "$H/wireless_wifi_sync.sh"
    _wait=0
    while [ ! -f "$H/disable_wireless" ]; do
        if [ -s /tmp/uaputl.cfg ] && ifconfig uap0 2>/dev/null | grep -q 'inet '; then
            sync_live_wifi
            if [ -n "${MHI2Q_CP_SSID:-}" ] && [ -n "${MHI2Q_CP_PASSPHRASE:-}" ]; then
                break
            fi
        fi
        if [ "$_wait" -lt 90 ]; then
            sleep 2
            _wait=$((_wait + 2))
        else
            sleep 5
        fi
    done
    [ ! -f "$H/disable_wireless" ] || exit 0
    sync_live_wifi
fi

# Mirror live-synced env to RAM so SI-spawned carplay_startup.sh (dio_manager) gets identical values.
# Write directly (QNX /tmp is /dev/shmem and does not support atomic rename/mv).
LIVE_ENV=/tmp/wireless_carplay_live.env
if cp "$CONFIG" "$LIVE_ENV" 2>/dev/null; then
    _sq() { printf '%s\n' "$1" | sed "s/'/'\\\\''/g"; }
    {
        echo "export MHI2Q_CP_SSID='$(_sq "${MHI2Q_CP_SSID:-}")'"
        echo "export MHI2Q_CP_PASSPHRASE='$(_sq "${MHI2Q_CP_PASSPHRASE:-}")'"
        echo "export MHI2Q_CP_CHANNEL='$(_sq "${MHI2Q_CP_CHANNEL:-11}")'"
        echo "export MHI2Q_CP_IP_ADDRESS='$(_sq "${MHI2Q_CP_IP_ADDRESS:-192.168.1.1}")'"
        echo "export MHI2Q_CP_DEVICE_ID='$(_sq "${MHI2Q_CP_DEVICE_ID:-}")'"
        echo "export MHI2Q_CP_BT_MAC='$(_sq "${MHI2Q_CP_BT_MAC:-}")'"
    } >> "$LIVE_ENV"
    chmod 600 "$LIVE_ENV" 2>/dev/null || true
    [ -s "$LIVE_ENV" ] && export MHI2Q_CP_ENV_FILE="$LIVE_ENV"
fi

IPL_CONFIG_DIR=${IPL_CONFIG_DIR:-/etc/eso/production}
IPL_CONFIG_DIR_DIO_MANAGER=${IPL_CONFIG_DIR_DIO_MANAGER:-$IPL_CONFIG_DIR}
LD_LIBRARY_PATH=${LD_LIBRARY_PATH:-/mnt/app/root/lib-target:/eso/lib:/mnt/app/usr/lib:/mnt/app/armle/lib:/mnt/app/armle/lib/dll:/mnt/app/armle/usr/lib}
export IPL_CONFIG_DIR IPL_CONFIG_DIR_DIO_MANAGER LD_LIBRARY_PATH
export MDNS_DIRECTLINK_IFACE=carplay0
export MHI2Q_CP_SI_CONTROL=${MHI2Q_CP_SI_CONTROL:-/tmp/mhi2q_si_control.sock}
case "$MHI2Q_CP_SI_CONTROL" in /*) ;; *) exit 78 ;; esac

[ -r "$IPL_CONFIG_DIR/framework.json" ] &&
[ -r "$IPL_CONFIG_DIR_DIO_MANAGER/dio_manager.json" ] || {
    echo '[wireless-si] factory framework/DIO configuration unavailable' >&2
    exit 78
}
[ -x "$H/mhi2q-wireless-daemon" ] && [ -x "$H/wireless_runtime" ] || exit 78

# Wait briefly (up to 30 s) for SI Stage-2 adapter control socket on early boot
_si_wait=0
while [ ! -S "$MHI2Q_CP_SI_CONTROL" ] && [ "$_si_wait" -lt 30 ]; do
    [ ! -f "$H/disable_wireless" ] || exit 0
    sleep 1
    _si_wait=$((_si_wait + 1))
done

echo "[wireless-si] starting: SSID=${MHI2Q_CP_SSID:-?} CH=${MHI2Q_CP_CHANNEL:-?} IP=${MHI2Q_CP_IP_ADDRESS:-?} DEV=${MHI2Q_CP_DEVICE_ID:-?} BT=${MHI2Q_CP_BT_MAC:-?} PASS_LEN=${#MHI2Q_CP_PASSPHRASE} I2C8=$([ -e /dev/i2c8 ] && echo yes || echo no) SI_SOCK=$([ -S "$MHI2Q_CP_SI_CONTROL" ] && echo yes || echo no)"

"$H/mhi2q-wireless-daemon" --check-config || {
    echo "[wireless-si] daemon --check-config FAILED (rc=$?)" >&2
    exit 78
}
exec "$H/wireless_runtime" "$H/mhi2q-wireless-daemon"
