#!/bin/sh
# Dynamic Wi-Fi sync for MHI2Q wireless CarPlay (QNX 6.5 pdksh compatible).
# Reads live SSID, Channel, IP, MAC, and hotspot passphrase without MicroPython or eMMC writes.
PATH=/proc/boot:/bin:/usr/bin:/usr/sbin:/sbin:/mnt/app/armle/bin:/mnt/app/armle/usr/bin:${PATH:-}
export PATH

_cp_hex_to_str() {
    _hx=$1; _out=
    while [ -n "$_hx" ]; do
        _b=${_hx%"${_hx#??}"}; _hx=${_hx#??}
        case $_b in
            [0-9a-fA-F][0-9a-fA-F])
                _d=$((0x$_b))
                [ "$_d" -eq 0 ] && break
                _out=$_out$(printf '%b' "\\0$((_d/64))$((_d/8%8))$((_d%8))") ;;
            *) break ;;
        esac
    done
    printf '%s' "$_out"
}

sync_live_wifi() {
    _cfg=${MHI2Q_UAPUTL_CFG:-/tmp/uaputl.cfg}
    _db=${MHI2Q_PERSIST_DB:-/mnt/persist/var/fw/persistence.sqlite}
    if [ -r "$_cfg" ]; then
        _ssid=$(awk '/^[ \t]*SSID[ \t]*=/{sub(/^[^=]*=[ \t]*/,""); if (/^"/) { sub(/^"/,""); sub(/".*$/,"") } else { sub(/[ \t]*#.*$/,""); sub(/[ \t]*$/,"") } print; exit}' "$_cfg" 2>/dev/null)
        _chan=$(awk '/^[ \t]*Channel[ \t]*=/{sub(/^[^=]*=[ \t]*/,""); sub(/[ \t]*#.*$/,""); sub(/^"/,""); sub(/"?[ \t]*$/,""); print; exit}' "$_cfg" 2>/dev/null)
        [ -n "$_ssid" ] && MHI2Q_CP_SSID="$_ssid"
        [ -n "$_chan" ] && MHI2Q_CP_CHANNEL="$_chan"
    fi
    _ifout=$(ifconfig uap0 2>/dev/null || true)
    if [ -n "$_ifout" ]; then
        _ip=$(printf '%s\n' "$_ifout" | awk '/inet /{print $2; exit}')
        _mac=$(printf '%s\n' "$_ifout" | awk '/address:/{print toupper($2); exit}')
        [ -n "$_ip" ] && MHI2Q_CP_IP_ADDRESS="$_ip"
        if [ -n "$_mac" ]; then
            MHI2Q_CP_DEVICE_ID="$_mac"
            # Preserve an explicit Bluetooth MAC from wireless_carplay.env;
            # on Marvell SD8787 the BT radio MAC can differ from uap0's Wi-Fi MAC.
            if [ -z "${MHI2Q_CP_BT_MAC:-}" ] || [ "${MHI2Q_CP_BT_MAC:-}" = "00:11:22:33:44:55" ]; then
                MHI2Q_CP_BT_MAC="$_mac"
            fi
        fi
    fi
    if command -v sqlite3 >/dev/null 2>&1 && [ -r "$_db" ]; then
        _phex=$(sqlite3 "$_db" \
            "SELECT hex(substr(d.value,4)) FROM \"persistence-data\" d JOIN \"persistence-partitions\" p ON p.id=d.partition WHERE p.name=28836065 AND d.key=39 LIMIT 1;" 2>/dev/null || true)
        if [ -n "$_phex" ]; then
            _pass=$(_cp_hex_to_str "$_phex")
            [ -n "$_pass" ] && MHI2Q_CP_PASSPHRASE="$_pass"
        fi
    fi
    if [ -z "${MHI2Q_CP_PASSPHRASE:-}" ]; then
        echo "[wireless-wifi] WARN: MHI2Q_CP_PASSPHRASE unreadable from env/sqlite; falling back to placeholder" >&2
        MHI2Q_CP_PASSPHRASE="11-qq-AA"
    fi
    [ -n "${MHI2Q_CP_CHANNEL:-}" ] || MHI2Q_CP_CHANNEL="11"
    [ -n "${MHI2Q_CP_IP_ADDRESS:-}" ] || MHI2Q_CP_IP_ADDRESS="192.168.1.1"
    export MHI2Q_CP_SSID MHI2Q_CP_CHANNEL MHI2Q_CP_IP_ADDRESS MHI2Q_CP_DEVICE_ID MHI2Q_CP_BT_MAC MHI2Q_CP_PASSPHRASE
    WIFI_SIG="${MHI2Q_CP_SSID:-}|${MHI2Q_CP_CHANNEL}|${MHI2Q_CP_IP_ADDRESS}|${MHI2Q_CP_DEVICE_ID:-}|${MHI2Q_CP_PASSPHRASE}"
}
