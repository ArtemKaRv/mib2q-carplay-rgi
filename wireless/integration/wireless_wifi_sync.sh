#!/bin/sh
# Dynamic Wi-Fi sync for MHI2Q wireless CarPlay (QNX 6.5 pdksh compatible).
# Uses only shell builtins + awk (verified present on MHI2Q QNX 6.5; no tr/sed \r quirks).
# Reads live SSID, Channel, uap0 IP, primary MAC, and dynamically PBKDF2-verifies
# the live plaintext AP password from /mnt/persist/var/fw/persistence.sqlite via mhi2q_ap_pass.

_uap_cfg_get() {
    _file="$1"
    _key="$2"
    [ -r "$_file" ] || return 1
    awk -v key="$_key" '
    {
        gsub(/\r/, "")
        sub(/^[ \t]+/, "")
        if ($0 == "" || substr($0, 1, 1) == "#") next
        eq = index($0, "=")
        if (eq == 0) next
        k = substr($0, 1, eq - 1)
        sub(/[ \t]+$/, "", k)
        if (k != key) next
        v = substr($0, eq + 1)
        sub(/^[ \t]+/, "", v)
        sub(/[ \t]+$/, "", v)
        if (length(v) >= 2 && substr(v, 1, 1) == "\"" && substr(v, length(v), 1) == "\"") {
            v = substr(v, 2, length(v) - 2)
        }
        print v
        exit 0
    }' "$_file" 2>/dev/null
}

# Match libairplay.so GetPrimaryMACAddress(): first UP non-lo0/non-carplay0 interface with 6-byte MAC.
_primary_if_mac() {
    ifconfig -a 2>/dev/null | awk '
    /^[a-zA-Z][^:]*:/ {
        iface = $1
        sub(/:.*/, "", iface)
        up = (index($0, "UP") > 0) ? 1 : 0
        next
    }
    /address:/ && up && iface != "lo0" && iface != "carplay0" {
        for (i = 1; i <= NF; i++) {
            if ($i == "address:" && (i + 1) <= NF) {
                m = toupper($(i + 1))
                if (m ~ /^[0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]$/) {
                    print m
                    exit 0
                }
            }
        }
    }'
}

sync_live_wifi() {
    _cfg=${MHI2Q_UAPUTL_CFG:-/tmp/uaputl.cfg}
    if [ -r "$_cfg" ]; then
        _ssid=$(_uap_cfg_get "$_cfg" SSID || true)
        _chan=$(_uap_cfg_get "$_cfg" Channel || true)
        _chan=${_chan%%,*}
        _psk=$(_uap_cfg_get "$_cfg" PSK || true)
        [ -n "$_ssid" ] && MHI2Q_CP_SSID="$_ssid"
        case "$_chan" in
            ''|*[!0-9]*|0) ;;
            *) MHI2Q_CP_CHANNEL="$_chan" ;;
        esac
        # If uaputl.cfg has an ASCII passphrase (8..63 chars), adopt it directly.
        # If it has a 64-hex raw PMK (stock MMI), dynamically read & PBKDF2-verify
        # the live plaintext password from /mnt/persist/var/fw/persistence.sqlite
        # via native mhi2q_ap_pass so password changes in MMI sync automatically.
        if [ -n "$_psk" ] && [ "${#_psk}" -ge 8 ] && [ "${#_psk}" -le 63 ]; then
            MHI2Q_CP_PASSPHRASE="$_psk"
        elif [ -n "$_psk" ] && [ "${#_psk}" -eq 64 ]; then
            _ap_bin=${MHI2Q_AP_PASS_BIN:-${H:-/mnt/app/root/hooks}/mhi2q_ap_pass}
            _ap_db=${MHI2Q_PERSISTENCE_DB:-/mnt/persist/var/fw/persistence.sqlite}
            if [ -x "$_ap_bin" ]; then
                _dyn_pass=$("$_ap_bin" "$_ap_db" "$_cfg" "${MHI2Q_CP_PASSPHRASE:-}" 2>/dev/null || true)
                if [ -n "$_dyn_pass" ] && [ "${#_dyn_pass}" -ge 8 ] && [ "${#_dyn_pass}" -le 63 ]; then
                    MHI2Q_CP_PASSPHRASE="$_dyn_pass"
                fi
            fi
        fi
    fi
    _ifout=$(ifconfig uap0 2>/dev/null || true)
    if [ -n "$_ifout" ]; then
        _ip=$(printf '%s\n' "$_ifout" | awk '/inet /{print $2; exit}')
        _uap_mac=$(printf '%s\n' "$_ifout" | awk '/address:/{print toupper($2); exit}')
        [ -n "$_ip" ] && MHI2Q_CP_IP_ADDRESS="$_ip"
        if [ -z "${MHI2Q_CP_DEVICE_ID:-}" ] || [ "${MHI2Q_CP_DEVICE_ID:-}" = "00:11:22:33:44:55" ]; then
            _pmac=$(_primary_if_mac || true)
            if [ -n "$_pmac" ]; then
                MHI2Q_CP_DEVICE_ID="$_pmac"
            elif [ -n "$_uap_mac" ]; then
                MHI2Q_CP_DEVICE_ID="$_uap_mac"
            fi
        fi
        if [ -z "${MHI2Q_CP_BT_MAC:-}" ] || [ "${MHI2Q_CP_BT_MAC:-}" = "00:11:22:33:44:55" ]; then
            [ -n "$_uap_mac" ] && MHI2Q_CP_BT_MAC="$_uap_mac"
        fi
    fi
    [ -n "${MHI2Q_CP_CHANNEL:-}" ] || MHI2Q_CP_CHANNEL="11"
    [ -n "${MHI2Q_CP_IP_ADDRESS:-}" ] || MHI2Q_CP_IP_ADDRESS="192.168.1.1"
    export MHI2Q_CP_SSID MHI2Q_CP_CHANNEL MHI2Q_CP_IP_ADDRESS MHI2Q_CP_DEVICE_ID MHI2Q_CP_BT_MAC MHI2Q_CP_PASSPHRASE
    WIFI_SIG="${MHI2Q_CP_SSID:-}|${MHI2Q_CP_CHANNEL}|${MHI2Q_CP_IP_ADDRESS}|${MHI2Q_CP_DEVICE_ID:-}|${#MHI2Q_CP_PASSPHRASE}"
}
