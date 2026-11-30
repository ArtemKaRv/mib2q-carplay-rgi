#!/bin/bash
set -euo pipefail

OUT="${OUT:-/out}"
INST="$OUT/install_wireless_MoreIncredibleBash/mod"
UNINST="$OUT/uninstall_wireless_MoreIncredibleBash/mod"

rm -rf "$OUT/install_wireless_MoreIncredibleBash" "$OUT/uninstall_wireless_MoreIncredibleBash" "$OUT/luka-wireless-p5092-auto.zip"
mkdir -p "$INST/base" "$INST/wireless/bin" "$INST/wireless/hooks" "$INST/wireless/scripts"
mkdir -p "$UNINST/base"

# 1. Embed the verified base installer & uninstaller
cp -R "$OUT/install_MoreIncredibleBash/mod/." "$INST/base/"
cp -R "$OUT/uninstall_MoreIncredibleBash/mod/." "$UNINST/base/"
# Also teach nested base/custom.sh to check ../../apps/sbin/beta/micropython directly
for bsh in "$INST/base/custom.sh" "$UNINST/base/custom.sh"; do
    sed -i 's|"\$D/../apps/sbin/beta/micropython"|"$D/../apps/sbin/beta/micropython" "$D/../../apps/sbin/beta/micropython"|g' "$bsh"
done

# 2. Embed the verified wireless-kit payloads
cp "$OUT/wireless-kit/bin/btstack" "$INST/wireless/bin/btstack"
cp "$OUT/wireless-kit/hooks/libcarplay_wireless_stock210.so" "$INST/wireless/hooks/"
cp "$OUT/wireless-kit/hooks/libcarplay_wireless_apac.so" "$INST/wireless/hooks/"
cp "$OUT/wireless-kit/hooks/libdio_receiver_bridge.stock210.so" "$INST/wireless/hooks/libdio_receiver_bridge.so"
cp "$OUT/wireless-kit/hooks/mhi2q-wireless-daemon" "$INST/wireless/hooks/"
cp "$OUT/wireless-kit/hooks/dio_owner_exec" "$INST/wireless/hooks/"
cp "$OUT/wireless-kit/hooks/wireless_dio_supervisor" "$INST/wireless/hooks/wireless_dio_supervisor_bin"
cp "$OUT/wireless-kit/hooks/wireless_runtime" "$INST/wireless/hooks/"
cp "$OUT/wireless-kit/hooks/mhi2q_mdns_probe" "$INST/wireless/hooks/"
cp "$OUT/wireless-kit/hooks/si_control_client" "$INST/wireless/hooks/"
cp "$OUT/wireless-kit/scripts/wireless_dio_supervisor.sh" "$INST/wireless/scripts/"
cp "$OUT/wireless-kit/scripts/wireless_si_runtime.sh" "$INST/wireless/scripts/"

# 2b. Live Wi-Fi parameter sync helper (reads live uap0 / uaputl.cfg / persistence.sqlite in RAM, zero eMMC writes)
cat > "$INST/wireless/scripts/wireless_wifi_sync.sh" <<'SYNCEOF'
#!/bin/sh
# Dynamic Wi-Fi sync for MHI2Q wireless CarPlay (QNX 6.5 pdksh compatible).
# Reads live SSID, Channel, IP, MAC, and hotspot passphrase without MicroPython or eMMC writes.

_cp_hex_to_str() {
    _hx=$1; _out=
    while [ -n "$_hx" ]; do
        _b=${_hx%"${_hx#??}"}; _hx=${_hx#??}
        case $_b in
            [0-9a-fA-F][0-9a-fA-F])
                _d=$((0x$_b))
                [ "$_d" -eq 0 ] && break
                _out=$_out$(printf "\\$((_d/64))$((_d/8%8))$((_d%8))") ;;
            *) break ;;
        esac
    done
    printf '%s' "$_out"
}

sync_live_wifi() {
    _cfg=${MHI2Q_UAPUTL_CFG:-/tmp/uaputl.cfg}
    _db=${MHI2Q_PERSIST_DB:-/mnt/persist/var/fw/persistence.sqlite}
    if [ -r "$_cfg" ]; then
        _ssid=$(awk -F= '/^[[:space:]]*SSID[[:space:]]*=/{gsub(/^[[:space:]"]+|[[:space:]"]+$/,"",$2); print $2; exit}' "$_cfg" 2>/dev/null)
        _chan=$(awk -F= '/^[[:space:]]*Channel[[:space:]]*=/{gsub(/^[[:space:]]+/,"",$2); print $2; exit}' "$_cfg" 2>/dev/null)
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
            MHI2Q_CP_BT_MAC="$_mac"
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
    [ -n "${MHI2Q_CP_PASSPHRASE:-}" ] || MHI2Q_CP_PASSPHRASE="11-qq-AA"
    [ -n "${MHI2Q_CP_CHANNEL:-}" ] || MHI2Q_CP_CHANNEL="11"
    [ -n "${MHI2Q_CP_IP_ADDRESS:-}" ] || MHI2Q_CP_IP_ADDRESS="192.168.1.1"
    export MHI2Q_CP_SSID MHI2Q_CP_CHANNEL MHI2Q_CP_IP_ADDRESS MHI2Q_CP_DEVICE_ID MHI2Q_CP_BT_MAC MHI2Q_CP_PASSPHRASE
    WIFI_SIG="${MHI2Q_CP_SSID:-}|${MHI2Q_CP_CHANNEL}|${MHI2Q_CP_IP_ADDRESS}|${MHI2Q_CP_DEVICE_ID:-}|${MHI2Q_CP_PASSPHRASE}"
}
SYNCEOF

cat > "$INST/wireless/scripts/wireless_dio_supervisor.sh" <<'SUPEOF'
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
SUPEOF

cat > "$INST/wireless/scripts/wireless_si_runtime.sh" <<'SIEOF'
#!/bin/sh
# Bootstrap/mDNS only. SI owns every media child and its watchdog.
H=${H:-/mnt/app/root/hooks}
export H
CP_ENV=${MHI2Q_CP_ENV_FILE:-${MHI2Q_CP_CONFIG:-$H/wireless_carplay.env}}
[ -r "$CP_ENV" ] || exit 78
. "$CP_ENV" || exit 78
[ -r "$H/wireless_wifi_sync.sh" ] && { . "$H/wireless_wifi_sync.sh"; sync_live_wifi; }
unset LD_PRELOAD
IPL_CONFIG_DIR=${IPL_CONFIG_DIR:-/etc/eso/production}
IPL_CONFIG_DIR_DIO_MANAGER=${IPL_CONFIG_DIR_DIO_MANAGER:-$IPL_CONFIG_DIR}
LD_LIBRARY_PATH=${LD_LIBRARY_PATH:-/mnt/app/root/lib-target:/eso/lib:/mnt/app/usr/lib:/mnt/app/armle/lib:/mnt/app/armle/lib/dll:/mnt/app/armle/usr/lib}
export IPL_CONFIG_DIR IPL_CONFIG_DIR_DIO_MANAGER LD_LIBRARY_PATH
[ -r "$IPL_CONFIG_DIR/framework.json" ] &&
[ -r "$IPL_CONFIG_DIR_DIO_MANAGER/dio_manager.json" ] || exit 78
export MHI2Q_CP_SI_CONTROL=${MHI2Q_CP_SI_CONTROL:-/tmp/mhi2q_si_control.sock}
case "$MHI2Q_CP_SI_CONTROL" in /*) ;; *) exit 78 ;; esac
[ -x "$H/mhi2q-wireless-daemon" ] && [ -x "$H/wireless_runtime" ] || exit 78
"$H/mhi2q-wireless-daemon" --check-config || exit 78
exec "$H/wireless_runtime" "$H/mhi2q-wireless-daemon"
SIEOF

# 3. Copy M.I.B. command.sh forwarder
cp "$OUT/install_MoreIncredibleBash/mod/command.sh" "$INST/command.sh"
cp "$OUT/uninstall_MoreIncredibleBash/mod/command.sh" "$UNINST/command.sh"

# 4. Write MicroPython helper for SHA-256 check, PF patch, and wireless_carplay.env generation
cat > "$INST/wireless/setup_wireless.py" <<'PYEOF'
"""On-unit helper (MicroPython/CPython): verify btstack SHA, patch PF uap0 rules,
and auto-generate wireless_carplay.env from live HU configuration."""
import os, sys
try:
    import hashlib
except ImportError:
    import uhashlib as hashlib
try:
    import binascii
except ImportError:
    import ubinascii as binascii

BT_STOCK_SHA = "bd0068b7323859637154d7d1badeadcd388bafd9e1011cfe640cd7b19cf43255"
BT_GRAFT_SHA = "fc5f2d787e0062e1c145101689095b363b51b42f861b8a900863fe0593b8d606"

PF_ANCHOR = "# WLAN to WLAN traffic\nblock in quick on $wlan_if from any to ($wlan_if)\n"
PF_MARKER = "# Wireless CarPlay on the local access point"
PF_RULES = (
    "# Wireless CarPlay on the local access point (adapted from MH2p PF)\n"
    "pass in quick on $wlan_if inet proto udp from any to 224.0.0.251 port 5353\n"
    "pass in quick on $wlan_if inet6 proto udp from any to FF02::FB port 5353\n"
    "pass in quick on $wlan_if proto tcp from any to ($wlan_if) port { 5000:5001, 5010, 6000:6001, 6030:6032, 6100, 6200, 7000:7001, 7100 } keep state allow-opts queue(med_out, med_ack)\n"
    "pass in quick on $wlan_if proto udp from any to ($wlan_if) port { 5001, 5020, 5353, 6000:6003, 6010:6011, 6020:6021, 7010:7011, 7070:7071 } keep state allow-opts queue(med_out, med_ack)\n"
    "\n"
)

def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            buf = f.read(16384)
            if not buf:
                break
            h.update(buf)
    return binascii.hexlify(h.digest()).decode()

def check_btstack(path):
    s = sha256_file(path)
    if s == BT_STOCK_SHA:
        print("STOCK:" + s)
        return 0
    if s == BT_GRAFT_SHA:
        print("GRAFTED:" + s)
        return 3
    print("UNKNOWN:" + s)
    return 1

def patch_pf(path):
    with open(path, "r") as f:
        txt = f.read()
    if PF_MARKER in txt:
        print("  PF already patched: " + path)
        return 0
    if PF_ANCHOR not in txt:
        print("  WARN PF anchor not found, skipped: " + path)
        return 0
    bak = path + ".carplay_wireless_stock"
    try:
        os.stat(bak)
    except OSError:
        with open(bak, "w") as bf:
            bf.write(txt)
    patched = txt.replace(PF_ANCHOR, PF_RULES + PF_ANCHOR, 1)
    tmp = path + ".new"
    with open(tmp, "w") as tf:
        tf.write(patched)
    os.rename(tmp, path)
    print("  PF patched: " + path)
    return 0

def main(argv):
    if len(argv) == 3 and argv[1] == "check_btstack":
        return check_btstack(argv[2])
    if len(argv) == 3 and argv[1] == "patch_pf":
        return patch_pf(argv[2])
    print("usage: setup_wireless.py check_btstack <path> | patch_pf <path>")
    return 2

if __name__ == "__main__":
    sys.exit(main(sys.argv))
PYEOF

# 5. Write automatic one-click M.I.B. installer custom.sh
cat > "$INST/custom.sh" <<'SHEOF'
#!/bin/sh
# Automatic M.I.B. installer: Clean luka-dev CarPlay (no watermark/PRISM)
# + Experimental Native Wireless CarPlay kit for MHI2Q_ER_AUG22_P5092_MU1329.
# QNX 6.5 /bin/sh (pdksh) compatible. Atomic backups + safe rollback.
set -u
PATH=/proc/boot:/bin:/usr/bin:/usr/sbin:/sbin:/mnt/app/armle/bin:/mnt/app/armle/usr/bin
export PATH
unset LD_PRELOAD

case $0 in */*) D=${0%/*} ;; *) D=. ;; esac
D=$(cd "$D" && pwd) || exit 1

if [ ! -d /mnt/app/eso/hmi/lsd ] && [ -d /net/mmx/mnt/app/eso/hmi/lsd ]; then
    exec on -f mmx /bin/sh "$D/custom.sh" "$@"
fi

echo "================================================================"
echo "  luka-dev Clean + Native Wireless CarPlay Installer (P5092)"
echo "================================================================"

# Locate MicroPython BEFORE Step 1 and export CARPLAY_MICROPYTHON for base/custom.sh
# (base/custom.sh sits one directory deeper in mod/base/, so its default $D/../apps/sbin/beta/micropython
# would look in mod/apps/ instead of the SD root).
MP="${CARPLAY_MICROPYTHON:-}"
if [ -z "$MP" ]; then
    for p in "$D/../apps/sbin/beta/micropython" "$D/../apps/sbin/micropython" \
             /fs/sda0/apps/sbin/beta/micropython /fs/sda1/apps/sbin/beta/micropython \
             /fs/sda0/apps/sbin/micropython /fs/sda1/apps/sbin/micropython \
             /net/mmx/fs/sda0/apps/sbin/beta/micropython /net/mmx/fs/sda1/apps/sbin/beta/micropython \
             /mnt/app/armle/usr/bin/micropython /usr/bin/micropython /bin/micropython \
             "$(command -v micropython 2>/dev/null || true)"; do
        if [ -n "$p" ] && [ -f "$p" ]; then MP="$p"; break; fi
    done
fi
[ -n "$MP" ] || { echo "FAILED: M.I.B. micropython not found (checked $D/../apps/sbin/beta/micropython)"; exit 1; }
export CARPLAY_MICROPYTHON="$MP"
echo "  MicroPython: $MP"

# --- Step 1: Run base CarPlay + Wi-Fi driver installer ---
echo ""
echo "=== [1/5] Installing base CarPlay mod + Wi-Fi driver 47a370bc ==="
/bin/sh "$D/base/custom.sh" install || {
    echo "FAILED: base CarPlay install failed. Wireless step aborted."
    exit 1
}

mount -uw /mnt/app    2>/dev/null || true
mount -uw /mnt/system 2>/dev/null || true
mount -uw /mnt/persist 2>/dev/null || true

W="$D/wireless"
H=/mnt/app/root/hooks
BT=/mnt/app/eso/bin/apps/btstack

# --- Step 2: Verify and install grafted btstack (P5092_MU1329 only) ---
echo ""
echo "=== [2/5] Verifying & installing P5092 btstack graft ==="
"$MP" -X heapsize=8M "$W/setup_wireless.py" check_btstack "$BT"
rc=$?
if [ "$rc" = "0" ]; then
    [ -f "$BT.carplay_stock" ] || cp -p "$BT" "$BT.carplay_stock" || { echo "FAILED: btstack backup"; exit 1; }
    cp "$W/bin/btstack" "$BT.new" && chmod 755 "$BT.new" && mv "$BT.new" "$BT" || {
        rm -f "$BT.new"
        echo "FAILED: btstack install"
        exit 1
    }
    echo "  btstack grafted (stock backed up to $BT.carplay_stock)"
elif [ "$rc" = "3" ]; then
    echo "  btstack already grafted"
else
    echo "FAILED: unexpected btstack SHA-256 (not P5092_MU1329). Preserved untouched."
    exit 1
fi

# --- Step 3: Install wireless-kit binaries & scripts ---
echo ""
echo "=== [3/5] Installing wireless-kit binaries to $H ==="
mkdir -p "$H" /mnt/persist/mhi2q-carplay/pairing
chmod 700 /mnt/persist/mhi2q-carplay/pairing
for f in "$W"/hooks/* "$W"/scripts/*; do
    [ -f "$f" ] || continue
    bn=${f##*/}
    cp "$f" "$H/$bn.new" && chmod 755 "$H/$bn.new" && mv "$H/$bn.new" "$H/$bn" || {
        rm -f "$H/$bn.new"
        echo "FAILED: copy $bn"
        exit 1
    }
    echo "  installed $H/$bn"
done

# --- Step 4: Patch PF firewall profiles for uap0 ---
echo ""
echo "=== [4/5] Patching PF firewall profiles for uap0 ==="
for pf in /mnt/system/etc/pf.conf /mnt/system/etc/pf.ecm0.conf /mnt/system/etc/pf.mlan0.conf /mnt/system/etc/pf.ppp0.conf; do
    [ -f "$pf" ] && "$MP" -X heapsize=8M "$W/setup_wireless.py" patch_pf "$pf"
done

# --- Step 5: Auto-generate wireless_carplay.env & rc.local hook ---
echo ""
echo "=== [5/5] Configuring wireless_carplay.env & rc.local ==="
ENV_FILE="$H/wireless_carplay.env"
if [ ! -f "$ENV_FILE" ]; then
    SSID=""
    CHAN="11"
    AP_IP=""
    PASS=""
    BT_MAC=""
    if [ -r /tmp/uaputl.cfg ]; then
        SSID=$(awk -F= '/^[[:space:]]*SSID[[:space:]]*=/{gsub(/^[[:space:]"]+|[[:space:]"]+$/,"",$2); print $2; exit}' /tmp/uaputl.cfg)
        CHAN=$(awk -F= '/^[[:space:]]*Channel[[:space:]]*=/{gsub(/^[[:space:]]+/,"",$2); print $2; exit}' /tmp/uaputl.cfg)
        [ -n "$CHAN" ] || CHAN="11"
    fi
    AP_IP=$(ifconfig uap0 2>/dev/null | awk '/inet /{print $2; exit}')
    [ -n "$AP_IP" ] || AP_IP="192.168.1.1"
    DEV_MAC=$(ifconfig uap0 2>/dev/null | awk '/address:/{print toupper($2); exit}')
    [ -n "$DEV_MAC" ] || DEV_MAC="00:11:22:33:44:55"
    BT_MAC="$DEV_MAC"
    if command -v sqlite3 >/dev/null 2>&1 && [ -r /mnt/persist/var/fw/persistence.sqlite ]; then
        PASS_HEX=$(sqlite3 /mnt/persist/var/fw/persistence.sqlite \
            "SELECT hex(substr(d.value,4)) FROM \"persistence-data\" d JOIN \"persistence-partitions\" p ON p.id=d.partition WHERE p.name=28836065 AND d.key=39 LIMIT 1;" 2>/dev/null || true)
        if [ -n "$PASS_HEX" ]; then
            PASS=$("$MP" -c "import ubinascii; b=ubinascii.unhexlify('$PASS_HEX'); i=b.find(b'\x00'); print((b[:i] if i>=0 else b).decode())" 2>/dev/null || true)
        fi
    fi
    [ -n "$PASS" ] || PASS="11-qq-AA"
    _sh_sq() { printf '%s' "$1" | sed "s/'/'\\\\''/g"; }
    BT_MAC_SQ=$(_sh_sq "$BT_MAC")
    DEV_MAC_SQ=$(_sh_sq "$DEV_MAC")
    SSID_SQ=$(_sh_sq "$SSID")
    PASS_SQ=$(_sh_sq "$PASS")
    CHAN_SQ=$(_sh_sq "$CHAN")
    AP_IP_SQ=$(_sh_sq "$AP_IP")
    cat > "$ENV_FILE" <<ENVEOF
# Auto-generated on HU by P5092 wireless installer
export MHI2Q_CP_RECEIVER=stock210
export MHI2Q_CP_SOURCE_VERSION=210.81
export MHI2Q_CP_AIRPLAY_PORT=5000
export MHI2Q_CP_WIRELESS_PAIRING=1
export MHI2Q_CP_WIRELESS_MEDIA=1
export MHI2Q_CP_WIRELESS_AUDIO=1
export MHI2Q_CP_PAIRING_DIR=/mnt/persist/mhi2q-carplay/pairing
export OWNER_FILE=/mnt/persist/.mhi2q_dio_generation
export MHI2Q_REQUIRE_BRIDGE_QUIESCE=1
export MHI2Q_CP_IE_INDEX=0
export MHI2Q_CP_BT_MAC='$BT_MAC_SQ'
export MHI2Q_CP_DEVICE_ID='$DEV_MAC_SQ'
export MHI2Q_CP_MODEL='AudiMIB2Q'
export MHI2Q_CP_SERIAL='P5092MU1329'
export MHI2Q_CP_HARDWARE='MHI2Q'
export MHI2Q_CP_SSID='$SSID_SQ'
export MHI2Q_CP_PASSPHRASE='$PASS_SQ'
export MHI2Q_CP_CHANNEL='$CHAN_SQ'
export MHI2Q_CP_IP_ADDRESS='$AP_IP_SQ'
ENVEOF
    chmod 600 "$ENV_FILE"
    echo "  generated $ENV_FILE (SSID=$SSID, CH=$CHAN, IP=$AP_IP)"
    [ -n "$PASS" ] || echo "  WARN: MHI2Q_CP_PASSPHRASE empty - set your MMI Wi-Fi hotspot password in $ENV_FILE"
    [ -n "$SSID" ] || echo "  WARN: MHI2Q_CP_SSID empty - enable MMI Wi-Fi hotspot and set SSID in $ENV_FILE"
else
    echo "  keeping existing $ENV_FILE"
fi

RC=/mnt/app/root/rc.local
if [ -f "$RC" ]; then
    if ! grep -q "wireless_dio_supervisor.sh" "$RC"; then
        [ -f "$RC.carplay_wireless_stock" ] || cp -p "$RC" "$RC.carplay_wireless_stock"
        cat >> "$RC" <<'RCEOF'

# Wireless CarPlay (remove or touch /mnt/app/root/hooks/disable_wireless to disable)
if [ ! -f /mnt/app/root/hooks/disable_wireless ] && [ -x /mnt/app/root/hooks/wireless_dio_supervisor.sh ]; then
    /bin/sh /mnt/app/root/hooks/wireless_dio_supervisor.sh >/tmp/wireless_carplay.log 2>&1 &
fi
RCEOF
        chmod 755 "$RC"
        echo "  added autostart entry to $RC (stock backed up to $RC.carplay_wireless_stock)"
    else
        echo "  $RC already has wireless autostart"
    fi
else
    echo "  WARN: $RC not found; start manually with /bin/sh $H/wireless_dio_supervisor.sh"
fi

sync
echo ""
echo "================================================================"
echo "  DONE! Clean CarPlay + Native Wireless installed."
echo "  Disconnect phone, wait 5s, and reboot the MMI."
echo "================================================================"
SHEOF

# 6. Write automatic one-click M.I.B. uninstaller custom.sh
cat > "$UNINST/custom.sh" <<'UNEOF'
#!/bin/sh
# Automatic M.I.B. uninstaller: restores btstack, PF profiles, rc.local,
# removes wireless-kit files, and runs base CarPlay uninstaller.
set -u
PATH=/proc/boot:/bin:/usr/bin:/usr/sbin:/sbin:/mnt/app/armle/bin:/mnt/app/armle/usr/bin
export PATH
unset LD_PRELOAD

case $0 in */*) D=${0%/*} ;; *) D=. ;; esac
D=$(cd "$D" && pwd) || exit 1

if [ ! -d /mnt/app/eso/hmi/lsd ] && [ -d /net/mmx/mnt/app/eso/hmi/lsd ]; then
    exec on -f mmx /bin/sh "$D/custom.sh" "$@"
fi

echo "=== [1/2] Removing Native Wireless CarPlay & restoring stock files ==="
mount -uw /mnt/app    2>/dev/null || true
mount -uw /mnt/system 2>/dev/null || true

BT=/mnt/app/eso/bin/apps/btstack
if [ -f "$BT.carplay_stock" ]; then
    mv "$BT.carplay_stock" "$BT" && chmod 755 "$BT" && echo "  restored stock $BT"
fi

for pf in /mnt/system/etc/pf.conf /mnt/system/etc/pf.ecm0.conf /mnt/system/etc/pf.mlan0.conf /mnt/system/etc/pf.ppp0.conf; do
    if [ -f "$pf.carplay_wireless_stock" ]; then
        mv "$pf.carplay_wireless_stock" "$pf" && chmod 644 "$pf" && echo "  restored $pf"
    fi
done

RC=/mnt/app/root/rc.local
if [ -f "$RC.carplay_wireless_stock" ]; then
    mv "$RC.carplay_wireless_stock" "$RC" && chmod 755 "$RC" && echo "  restored $RC"
fi

H=/mnt/app/root/hooks
# Stop running wireless supervisor & daemon cleanly before removing hooks
[ -d "$H" ] && : > "$H/disable_wireless" 2>/dev/null || true
if command -v slay >/dev/null 2>&1; then
    slay -f wireless_dio_supervisor_bin mhi2q-wireless-daemon wireless_runtime 2>/dev/null || true
fi
for f in libcarplay_wireless_stock210.so libcarplay_wireless_apac.so libdio_receiver_bridge.so \
         mhi2q-wireless-daemon dio_owner_exec wireless_dio_supervisor_bin wireless_runtime \
         mhi2q_mdns_probe si_control_client wireless_dio_supervisor.sh wireless_si_runtime.sh \
         wireless_wifi_sync.sh wireless_carplay.env disable_wireless; do
    rm -f "$H/$f"
done

echo "=== [2/2] Running base CarPlay uninstaller ==="
MP="${CARPLAY_MICROPYTHON:-}"
if [ -z "$MP" ]; then
    for p in "$D/../apps/sbin/beta/micropython" "$D/../apps/sbin/micropython" \
             /fs/sda0/apps/sbin/beta/micropython /fs/sda1/apps/sbin/beta/micropython \
             /fs/sda0/apps/sbin/micropython /fs/sda1/apps/sbin/micropython \
             /net/mmx/fs/sda0/apps/sbin/beta/micropython /net/mmx/fs/sda1/apps/sbin/beta/micropython \
             /mnt/app/armle/usr/bin/micropython /usr/bin/micropython /bin/micropython \
             "$(command -v micropython 2>/dev/null || true)"; do
        if [ -n "$p" ] && [ -f "$p" ]; then MP="$p"; break; fi
    done
fi
[ -n "$MP" ] && export CARPLAY_MICROPYTHON="$MP"
/bin/sh "$D/base/custom.sh"
sync
echo "DONE (wireless + base uninstall). Reboot the MMI."
UNEOF

# Normalize LF and permissions on all scripts, syntax-check with sh -n
find "$OUT/install_wireless_MoreIncredibleBash" "$OUT/uninstall_wireless_MoreIncredibleBash" -name '*.sh' -exec sed -i 's/\r$//' {} +
find "$OUT/install_wireless_MoreIncredibleBash" "$OUT/uninstall_wireless_MoreIncredibleBash" -name '*.py' -exec sed -i 's/\r$//' {} +
find "$OUT/install_wireless_MoreIncredibleBash" "$OUT/uninstall_wireless_MoreIncredibleBash" -name '*.sh' -exec chmod 755 {} +
sh -n "$INST/custom.sh"
sh -n "$UNINST/custom.sh"
sh -n "$INST/wireless/scripts/wireless_wifi_sync.sh"
sh -n "$INST/wireless/scripts/wireless_dio_supervisor.sh"
sh -n "$INST/wireless/scripts/wireless_si_runtime.sh"
python3 -m py_compile "$INST/wireless/setup_wireless.py"
find "$OUT/install_wireless_MoreIncredibleBash" "$OUT/uninstall_wireless_MoreIncredibleBash" -type d -name '__pycache__' -exec rm -rf {} +

(cd "$OUT" && zip -qr luka-wireless-p5092-auto.zip install_wireless_MoreIncredibleBash uninstall_wireless_MoreIncredibleBash)
echo "CRLF in new .sh: $(find "$OUT/install_wireless_MoreIncredibleBash" "$OUT/uninstall_wireless_MoreIncredibleBash" -name '*.sh' -exec grep -l $'\r' {} + | wc -l)"
ls -lh "$OUT/luka-wireless-p5092-auto.zip" "$OUT/install_wireless_MoreIncredibleBash/mod" "$OUT/uninstall_wireless_MoreIncredibleBash/mod"
