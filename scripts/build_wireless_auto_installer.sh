#!/usr/bin/env bash
# Package an automatic 1-click M.I.B. SD-card installer + uninstaller for
# Base CarPlay RGI + Native Wireless CarPlay (stock210) on P5092/MU1329.
#
# Expected inputs:
#   OUT (default: $REPO/build/auto-out) containing:
#     install_MoreIncredibleBash/
#     uninstall_MoreIncredibleBash/
#     wireless-kit/bin/btstack
#     wireless-kit/hooks/{libcarplay_wireless_stock210.so,libcarplay_wireless_apac.so,
#                         libdio_receiver_bridge.stock210.so,mhi2q-wireless-daemon,
#                         dio_owner_exec,wireless_dio_supervisor,wireless_runtime,
#                         mhi2q_mdns_probe,si_control_client}
#     wireless-kit/scripts/{wireless_dio_supervisor.sh,wireless_si_runtime.sh,wireless_wifi_sync.sh}
#
# Output:
#   $OUT/install_wireless_MoreIncredibleBash/
#   $OUT/uninstall_wireless_MoreIncredibleBash/
#   $OUT/luka-wireless-p5092-auto.zip
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/.." && pwd)"
OUT="${OUT:-$REPO/build/auto-out}"
KIT="$OUT/wireless-kit"

[ -d "$OUT/install_MoreIncredibleBash/mod" ] || { echo "ERROR: missing $OUT/install_MoreIncredibleBash/mod" >&2; exit 1; }
[ -d "$OUT/uninstall_MoreIncredibleBash/mod" ] || { echo "ERROR: missing $OUT/uninstall_MoreIncredibleBash/mod" >&2; exit 1; }
[ -f "$KIT/bin/btstack" ] || { echo "ERROR: missing $KIT/bin/btstack" >&2; exit 1; }
[ -f "$KIT/hooks/libcarplay_wireless_stock210.so" ] || { echo "ERROR: missing $KIT/hooks/libcarplay_wireless_stock210.so" >&2; exit 1; }
[ -f "$KIT/hooks/mhi2q-wireless-daemon" ] || { echo "ERROR: missing $KIT/hooks/mhi2q-wireless-daemon" >&2; exit 1; }
[ -f "$KIT/si/smartphone_integrator" ] || { echo "ERROR: missing $KIT/si/smartphone_integrator" >&2; exit 1; }
[ -f "$KIT/si/libsi_adapter.so" ] || { echo "ERROR: missing $KIT/si/libsi_adapter.so" >&2; exit 1; }
[ -f "$KIT/si/si_startup" ] || { echo "ERROR: missing $KIT/si/si_startup" >&2; exit 1; }

# Generate owner-aware carplay_startup.sh wrapper for stock210 wireless + wired coexistence
python3 "$REPO/wireless/integration/build_wrapper_candidate.py" --stock210 --property-handoff
WRAPPER="$REPO/wireless/integration/out/carplay_startup.stock210.offline.sh"
[ -f "$WRAPPER" ] || { echo "ERROR: wrapper generation failed" >&2; exit 1; }

INST="$OUT/install_wireless_MoreIncredibleBash"
UNINST="$OUT/uninstall_wireless_MoreIncredibleBash"
rm -rf "$INST" "$UNINST" "$OUT/luka-wireless-p5092-auto.zip"

mkdir -p "$INST/mod/base" "$INST/mod/wireless/bin" "$INST/mod/wireless/hooks" "$INST/mod/wireless/scripts" "$INST/mod/wireless/si"
mkdir -p "$UNINST/mod/base"

# 1. Stage base M.I.B. installer & uninstaller
cp -R "$OUT/install_MoreIncredibleBash/mod/." "$INST/mod/base/"
cp "$OUT/install_MoreIncredibleBash/mod/command.sh" "$INST/mod/command.sh"
cp -R "$OUT/uninstall_MoreIncredibleBash/mod/." "$UNINST/mod/base/"
cp "$OUT/uninstall_MoreIncredibleBash/mod/command.sh" "$UNINST/mod/command.sh"

# 2. Stage wireless-kit binaries with canonical on-unit basenames
cp "$KIT/bin/btstack" "$INST/mod/wireless/bin/btstack"
cp "$KIT/hooks/libcarplay_wireless_stock210.so" "$INST/mod/wireless/hooks/libcarplay_wireless_stock210.so"
cp "$KIT/hooks/libcarplay_wireless_apac.so" "$INST/mod/wireless/hooks/libcarplay_wireless_apac.so"
if [ -f "$KIT/hooks/libdio_receiver_bridge.stock210.so" ]; then
    cp "$KIT/hooks/libdio_receiver_bridge.stock210.so" "$INST/mod/wireless/hooks/libdio_receiver_bridge.so"
else
    cp "$KIT/hooks/libdio_receiver_bridge.so" "$INST/mod/wireless/hooks/libdio_receiver_bridge.so"
fi
cp "$KIT/hooks/mhi2q-wireless-daemon" "$INST/mod/wireless/hooks/mhi2q-wireless-daemon"
cp "$KIT/hooks/dio_owner_exec" "$INST/mod/wireless/hooks/dio_owner_exec"
if [ -f "$KIT/hooks/wireless_dio_supervisor" ]; then
    cp "$KIT/hooks/wireless_dio_supervisor" "$INST/mod/wireless/hooks/wireless_dio_supervisor_bin"
else
    cp "$KIT/hooks/wireless_dio_supervisor_bin" "$INST/mod/wireless/hooks/wireless_dio_supervisor_bin"
fi
cp "$KIT/hooks/wireless_runtime" "$INST/mod/wireless/hooks/wireless_runtime"
cp "$KIT/hooks/mhi2q_mdns_probe" "$INST/mod/wireless/hooks/mhi2q_mdns_probe"
cp "$KIT/hooks/mhi2q_ap_pass" "$INST/mod/wireless/hooks/mhi2q_ap_pass"
cp "$KIT/hooks/si_control_client" "$INST/mod/wireless/hooks/si_control_client"
cp "$WRAPPER" "$INST/mod/wireless/hooks/carplay_startup.sh"

cp "$REPO/wireless/integration/wireless_dio_supervisor.sh" "$INST/mod/wireless/scripts/wireless_dio_supervisor.sh"
cp "$REPO/wireless/integration/wireless_si_runtime.sh" "$INST/mod/wireless/scripts/wireless_si_runtime.sh"
cp "$REPO/wireless/integration/wireless_wifi_sync.sh" "$INST/mod/wireless/scripts/wireless_wifi_sync.sh"
cp "$KIT/si/smartphone_integrator" "$INST/mod/wireless/si/smartphone_integrator"
cp "$KIT/si/libsi_adapter.so" "$INST/mod/wireless/si/libsi_adapter.so"
cp "$KIT/si/si_startup" "$INST/mod/wireless/si/si_startup"
SI_LAUNCHER_SHA=$(sha256sum "$KIT/si/si_startup" | awk '{print $1}')

# 3. Write on-unit MicroPython/CPython helper:
#    - check_btstack <path>
#    - patch_pf <path>
#    - read_ap_pass <persistence.sqlite> <uaputl.cfg> [extra_candidate]
cat > "$INST/mod/wireless/setup_wireless.py" <<'PYEOF'
"""On-unit helper (MicroPython/CPython): btstack SHA check, PF patcher, and
cryptographically PBKDF2-verified AP password reader from persistence.sqlite."""
import os, sys, struct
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
SI_STOCK_SHAS = (
    "ac614c59f9b022b55151f2fef7983dca65631a2223830aa8ac83199305069239",
    "4115c34a4ad4162b75a6cc5ad161b68fd3de490a675f9e1e3210cbe56be6f074",
)
SI_LAUNCHER_SHA = "__SI_LAUNCHER_SHA__"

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

def check_si(path):
    s = sha256_file(path)
    if s in SI_STOCK_SHAS:
        print("STOCK_OR_REARM:" + s)
        return 0
    if s == SI_LAUNCHER_SHA:
        print("LAUNCHER:" + s)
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

def _hmac_sha1(key, msg):
    if len(key) > 64:
        key = hashlib.sha1(key).digest()
    if len(key) < 64:
        key = key + (b"\x00" * (64 - len(key)))
    o_key = bytes([b ^ 0x5C for b in key])
    i_key = bytes([b ^ 0x36 for b in key])
    inner = hashlib.sha1(i_key + msg).digest()
    return hashlib.sha1(o_key + inner).digest()

def pbkdf2_wpa2_hex(password_str, ssid_str):
    pw = password_str.encode("utf-8")
    salt = ssid_str.encode("utf-8")
    if len(pw) > 64:
        pw = hashlib.sha1(pw).digest()
    if len(pw) < 64:
        pw = pw + (b"\x00" * (64 - len(pw)))
    o_key = bytes([b ^ 0x5C for b in pw])
    i_key = bytes([b ^ 0x36 for b in pw])
    out = bytearray()
    for blk in (1, 2):
        u = hashlib.sha1(o_key + hashlib.sha1(i_key + salt + struct.pack(">I", blk)).digest()).digest()
        acc = bytearray(u)
        for _ in range(4095):
            u = hashlib.sha1(o_key + hashlib.sha1(i_key + u).digest()).digest()
            for j in range(20):
                acc[j] ^= u[j]
        out.extend(acc)
    return binascii.hexlify(bytes(out[:32])).decode().lower()

def parse_uap_cfg(path):
    res = {}
    with open(path, "r") as f:
        for raw in f:
            line = raw.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            k, v = line.split("=", 1)
            k = k.strip()
            v = v.strip()
            if len(v) >= 2 and v[0] == '"' and v[-1] == '"':
                v = v[1:-1]
            if k not in res:
                res[k] = v
    return res

def _read_varint(buf, pos):
    val = 0
    for i in range(8):
        b = buf[pos + i]
        val = (val << 7) | (b & 0x7F)
        if not (b & 0x80):
            return val, pos + i + 1
    b = buf[pos + 8]
    return (val << 8) | b, pos + 9

def _decode_record(payload):
    hdr_len, pos = _read_varint(payload, 0)
    stypes = []
    while pos < hdr_len:
        st, pos = _read_varint(payload, pos)
        stypes.append(st)
    vals = []
    dpos = hdr_len
    for st in stypes:
        if st == 0:
            vals.append(None)
        elif st == 1:
            vals.append(struct.unpack(">b", payload[dpos:dpos+1])[0]); dpos += 1
        elif st == 2:
            vals.append(struct.unpack(">h", payload[dpos:dpos+2])[0]); dpos += 2
        elif st == 3:
            b = payload[dpos:dpos+3]
            v = (b[0] << 16) | (b[1] << 8) | b[2]
            if v & 0x800000: v -= 0x1000000
            vals.append(v); dpos += 3
        elif st == 4:
            vals.append(struct.unpack(">i", payload[dpos:dpos+4])[0]); dpos += 4
        elif st == 5:
            b = payload[dpos:dpos+6]
            v = 0
            for x in b: v = (v << 8) | x
            if v & (1 << 47): v -= (1 << 48)
            vals.append(v); dpos += 6
        elif st == 6:
            vals.append(struct.unpack(">q", payload[dpos:dpos+8])[0]); dpos += 8
        elif st == 7:
            vals.append(struct.unpack(">d", payload[dpos:dpos+8])[0]); dpos += 8
        elif st == 8:
            vals.append(0)
        elif st == 9:
            vals.append(1)
        elif st >= 12 and (st & 1) == 0:
            n = (st - 12) // 2
            vals.append(payload[dpos:dpos+n]); dpos += n
        elif st >= 13 and (st & 1) == 1:
            n = (st - 13) // 2
            try:
                vals.append(payload[dpos:dpos+n].decode("utf-8"))
            except Exception:
                vals.append(payload[dpos:dpos+n])
            dpos += n
        else:
            vals.append(None)
    return vals

def _walk_table(f, page_size, root_pg):
    rows = []
    stack = [root_pg]
    seen = set()
    while stack:
        pg = stack.pop()
        if pg in seen or pg <= 0:
            continue
        seen.add(pg)
        f.seek((pg - 1) * page_size)
        buf = f.read(page_size)
        if len(buf) < 12:
            continue
        hdr_off = 100 if pg == 1 else 0
        ptype = buf[hdr_off]
        ncells = struct.unpack(">H", buf[hdr_off+3:hdr_off+5])[0]
        if ptype == 0x05:
            right_pg = struct.unpack(">I", buf[hdr_off+8:hdr_off+12])[0]
            stack.append(right_pg)
            ptr_off = hdr_off + 12
            for i in range(ncells):
                cpos = struct.unpack(">H", buf[ptr_off+2*i:ptr_off+2*i+2])[0]
                left_pg = struct.unpack(">I", buf[cpos:cpos+4])[0]
                stack.append(left_pg)
        elif ptype == 0x0D:
            ptr_off = hdr_off + 8
            usable = page_size
            max_local = usable - 35
            for i in range(ncells):
                cpos = struct.unpack(">H", buf[ptr_off+2*i:ptr_off+2*i+2])[0]
                plen, p = _read_varint(buf, cpos)
                rowid, p = _read_varint(buf, p)
                if plen <= max_local and p + plen <= len(buf):
                    payload = buf[p:p+plen]
                    try:
                        rows.append((rowid, _decode_record(payload)))
                    except Exception:
                        pass
    return rows

def read_sqlite_ap_pass(db_path):
    candidates = []
    with open(db_path, "rb") as f:
        hdr = f.read(100)
        if len(hdr) < 100 or not hdr.startswith(b"SQLite format 3\x00"):
            return candidates
        page_size = struct.unpack(">H", hdr[16:18])[0]
        if page_size == 1:
            page_size = 65536
        master = _walk_table(f, page_size, 1)
        roots = {}
        for _, cols in master:
            if len(cols) >= 4 and cols[0] == "table" and isinstance(cols[1], str):
                roots[cols[1]] = cols[3]
        part_root = roots.get("persistence-partitions")
        data_root = roots.get("persistence-data")
        if part_root and data_root:
            target_pids = set()
            for rowid, cols in _walk_table(f, page_size, part_root):
                # persistence-partitions: look for logical partition 0x01B800E1 (28836065)
                if 0x01B800E1 in cols:
                    target_pids.add(rowid)
                    if cols and isinstance(cols[0], int):
                        target_pids.add(cols[0])
            for _, cols in _walk_table(f, page_size, data_root):
                # Expect partition id in cols, key 39 in cols, type 2, and bytes blob
                if not any(c in target_pids for c in cols if isinstance(c, int)):
                    continue
                if 39 not in cols:
                    continue
                for c in cols:
                    if isinstance(c, (bytes, bytearray)) and len(c) >= 11 and c[0] == 0:
                        slen = (c[1] << 8) | c[2]
                        if slen == len(c) - 3 and 8 <= slen <= 63:
                            try:
                                s = c[3:].decode("utf-8")
                                if "\x00" not in s and s not in candidates:
                                    candidates.append(s)
                            except Exception:
                                pass
    return candidates

def read_ap_pass(db_path, uap_cfg_path, extra_cand=None):
    cfg = parse_uap_cfg(uap_cfg_path)
    ssid = cfg.get("SSID", "")
    psk = cfg.get("PSK", "")
    if not ssid or not psk:
        return 1
    if 8 <= len(psk) <= 63:
        print(psk)
        return 0
    if len(psk) != 64:
        return 1
    psk_l = psk.lower()
    cands = []
    if extra_cand and 8 <= len(extra_cand) <= 63:
        cands.append(extra_cand)
    try:
        for c in read_sqlite_ap_pass(db_path):
            if c not in cands:
                cands.append(c)
    except Exception:
        pass
    for c in cands:
        if pbkdf2_wpa2_hex(c, ssid) == psk_l:
            print(c)
            return 0
    return 1

def main(argv):
    if len(argv) == 3 and argv[1] == "check_btstack":
        return check_btstack(argv[2])
    if len(argv) == 3 and argv[1] == "check_si":
        return check_si(argv[2])
    if len(argv) == 3 and argv[1] == "patch_pf":
        return patch_pf(argv[2])
    if len(argv) in (4, 5) and argv[1] == "read_ap_pass":
        return read_ap_pass(argv[2], argv[3], argv[4] if len(argv) == 5 else None)
    print("usage: setup_wireless.py check_btstack|check_si|patch_pf <p> | read_ap_pass <db> <cfg> [cand]")
    return 2

if __name__ == "__main__":
    sys.exit(main(sys.argv))
PYEOF
sed -i "s/__SI_LAUNCHER_SHA__/$SI_LAUNCHER_SHA/g" "$INST/mod/wireless/setup_wireless.py"

# 4. Write 1-click M.I.B. wireless installer (QNX 6.5 pdksh compatible)
cat > "$INST/mod/custom.sh" <<'INSTEOF'
#!/bin/sh
# Automatic M.I.B. installer: CarPlay RGI + Native Wireless CarPlay (stock210)
# Target: MHI2Q_ER_AUG22_P5092_MU1329. QNX 6.5 /bin/sh (pdksh) compatible.
set -u
PATH=/proc/boot:/bin:/usr/bin:/usr/sbin:/sbin:/mnt/app/armle/bin:/mnt/app/armle/usr/bin:/mnt/app/armle/sbin:/mnt/app/armle/usr/sbin
export PATH
unset LD_PRELOAD

case $0 in */*) D=${0%/*} ;; *) D=. ;; esac
D=$(cd "$D" && pwd) || exit 1

if [ ! -d /mnt/app/eso/hmi/lsd ] && [ -d /net/mmx/mnt/app/eso/hmi/lsd ]; then
    exec on -f mmx /bin/sh "$D/custom.sh" "$@"
fi

echo "================================================================"
echo "  MHI2Q CarPlay RGI + Native Wireless Auto-Installer (P5092)"
echo "================================================================"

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
[ -n "$MP" ] || { echo "FAILED: M.I.B. micropython not found"; exit 1; }
export CARPLAY_MICROPYTHON="$MP"
echo "  MicroPython: $MP"

# If re-installing over a previous SI Stage-2 install, restore the real SI binary
# first so base/custom.sh can cleanly verify/patch smartphone_integrator.
SI_BIN=/mnt/app/eso/bin/apps/smartphone_integrator
if [ -f "$SI_BIN.carplay_wireless_stock" ]; then
    mount -uw /mnt/app 2>/dev/null || true
    mv -f "$SI_BIN.carplay_wireless_stock" "$SI_BIN" && chmod 755 "$SI_BIN" && echo "  restored $SI_BIN before base install"
fi

# --- Step 1: Base CarPlay RGI + Wi-Fi driver 47a370bc ---
echo ""
echo "=== [1/6] Installing base CarPlay mod + Wi-Fi driver ==="
/bin/sh "$D/base/custom.sh" install || {
    echo "FAILED: base CarPlay install failed. Wireless step aborted."
    exit 1
}

mount -uw /mnt/app     2>/dev/null || true
mount -uw /mnt/system  2>/dev/null || true
mount -uw /mnt/persist 2>/dev/null || true

W="$D/wireless"
H=/mnt/app/root/hooks
BT=/mnt/app/eso/bin/apps/btstack

# --- Step 2: Verify and install P5092 btstack graft + detached autostart wrapper ---
echo ""
echo "=== [2/6] Verifying & installing P5092 btstack graft + autostart wrapper ==="
BT_DIR=/mnt/app/eso/bin/apps/wcp
BT_BIN="$BT_DIR/btstack"
mkdir -p "$BT_DIR"
if grep -q "MHI2Q_WCP_BTSTACK_WRAPPER" "$BT" 2>/dev/null && [ -f "$BT_BIN" ]; then
    "$MP" -X heapsize=8M "$W/setup_wireless.py" check_btstack "$BT_BIN"
    rc=$?
else
    "$MP" -X heapsize=8M "$W/setup_wireless.py" check_btstack "$BT"
    rc=$?
    if [ "$rc" = "0" ]; then
        [ -f "$BT.carplay_stock" ] || cp -p "$BT" "$BT.carplay_stock" || { echo "FAILED: btstack backup"; exit 1; }
    fi
fi
if [ "$rc" = "0" ] || [ "$rc" = "3" ]; then
    cp "$W/bin/btstack" "$BT_BIN.new" && chmod 755 "$BT_BIN.new" && mv "$BT_BIN.new" "$BT_BIN" || {
        rm -f "$BT_BIN.new"
        echo "FAILED: btstack binary install"
        exit 1
    }
    cat > "$BT.new" <<'BTWRAPEOF'
#!/bin/sh
# MHI2Q_WCP_BTSTACK_WRAPPER - starts SI Stage-2 wireless runtime (double-fork detached)
# and execs the grafted P5092 btstack (preserving exact PID).
if [ ! -f /mnt/app/root/hooks/disable_wireless ] && [ -x /mnt/app/root/hooks/wireless_si_runtime.sh ]; then
    if ! pidin arg 2>/dev/null | grep -q '[w]ireless_runtime' && \
       ! pidin arg 2>/dev/null | grep -q '[w]ireless_si_runtime'; then
        (
            (
                unset LD_PRELOAD
                exec /bin/sh /mnt/app/root/hooks/wireless_si_runtime.sh >/tmp/wireless_carplay.log 2>&1
            ) </dev/null >/dev/null 2>&1 &
        )
    fi
fi
exec /mnt/app/eso/bin/apps/wcp/btstack "$@"
BTWRAPEOF
    chmod 755 "$BT.new" && mv "$BT.new" "$BT" || {
        rm -f "$BT.new"
        echo "FAILED: btstack wrapper install"
        exit 1
    }
    echo "  btstack grafted + SI-mode autostart wrapper installed (stock backup: $BT.carplay_stock)"
else
    echo "FAILED: unexpected btstack SHA-256 (not P5092_MU1329). Preserved untouched."
    exit 1
fi

# --- Step 2b: Verify and install EU P5092 SI Stage-2 (HMI admission & focus) ---
echo ""
echo "=== [2b/6] Installing P5092 SI Stage-2 (smartphone_integrator + libsi_adapter.so) ==="
SI_DIR=/mnt/app/root/si-wireless
mkdir -p "$SI_DIR"
"$MP" -X heapsize=8M "$W/setup_wireless.py" check_si "$SI_BIN"
si_rc=$?
if [ "$si_rc" = "0" ]; then
    [ -f "$SI_BIN.carplay_wireless_stock" ] || cp -p "$SI_BIN" "$SI_BIN.carplay_wireless_stock" || {
        echo "FAILED: smartphone_integrator backup"
        exit 1
    }
fi
if [ "$si_rc" = "0" ] || [ "$si_rc" = "3" ]; then
    cp "$W/si/smartphone_integrator" "$SI_DIR/smartphone_integrator.new" && \
        chmod 755 "$SI_DIR/smartphone_integrator.new" && \
        mv "$SI_DIR/smartphone_integrator.new" "$SI_DIR/smartphone_integrator" || {
        rm -f "$SI_DIR/smartphone_integrator.new"
        echo "FAILED: SI candidate install"
        exit 1
    }
    cp "$W/si/libsi_adapter.so" "$SI_DIR/libsi_adapter.so.new" && \
        chmod 755 "$SI_DIR/libsi_adapter.so.new" && \
        mv "$SI_DIR/libsi_adapter.so.new" "$SI_DIR/libsi_adapter.so" || {
        rm -f "$SI_DIR/libsi_adapter.so.new"
        echo "FAILED: libsi_adapter.so install"
        exit 1
    }
    cp "$W/si/si_startup" "$SI_BIN.new" && \
        chmod 755 "$SI_BIN.new" && \
        mv "$SI_BIN.new" "$SI_BIN" || {
        rm -f "$SI_BIN.new"
        echo "FAILED: si_startup launcher install"
        exit 1
    }
    echo "  P5092 SI Stage-2 installed ($SI_DIR + launcher at $SI_BIN; backup: $SI_BIN.carplay_wireless_stock)"
else
    echo "FAILED: unexpected smartphone_integrator SHA-256 (not P5092_MU1329). Preserved untouched."
    exit 1
fi

# --- Step 3: Ensure stock start-ap.sh (undo any legacy passphrase wrapper) ---
echo ""
echo "=== [3/6] Ensuring stock start-ap.sh (MMI Wi-Fi password untouched) ==="
START_AP=/mnt/app/eso/telephone/start-ap.sh
START_AP_BAK=/mnt/app/eso/telephone/start-ap.sh.carplay_wireless_stock
if [ -f "$START_AP_BAK" ]; then
    mv -f "$START_AP_BAK" "$START_AP" && chmod 755 "$START_AP" && echo "  restored stock $START_AP"
else
    echo "  $START_AP is already stock"
fi
rm -f /tmp/uaputl_wcp.cfg /tmp/mhi2q_wcp_boot

# --- Step 4: Install wireless-kit binaries & scripts ---
echo ""
echo "=== [4/6] Installing wireless-kit binaries & owner-aware wrapper to $H ==="
mkdir -p "$H" /mnt/persist/mhi2q-carplay/pairing
chmod 700 /mnt/persist/mhi2q-carplay/pairing
# Preserve full audio policy written by base/custom.sh gate_audio()
AMP_EXT_LINE=""
AMP_DEVA_LINE=""
AMP_SPATIAL_LINE=""
AMP_ATMOS_LINE=""
if [ -r "$H/carplay_startup.sh" ]; then
    AMP_EXT_LINE=$(grep '^export AUDIO_EXTERNAL_AMP=' "$H/carplay_startup.sh" 2>/dev/null | head -n 1 || true)
    AMP_DEVA_LINE=$(grep '^export AUDIO_DEVA_PATCHED=' "$H/carplay_startup.sh" 2>/dev/null | head -n 1 || true)
    AMP_SPATIAL_LINE=$(grep '^export AUDIO_SPATIAL=' "$H/carplay_startup.sh" 2>/dev/null | head -n 1 || true)
    AMP_ATMOS_LINE=$(grep '^export AUDIO_SPATIAL_ATMOS=' "$H/carplay_startup.sh" 2>/dev/null | head -n 1 || true)
fi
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
if [ -n "$AMP_EXT_LINE" ] && [ -f "$H/carplay_startup.sh" ]; then
    _tmp="$H/carplay_startup.sh.amp"
    awk -v ext="$AMP_EXT_LINE" -v deva="$AMP_DEVA_LINE" \
        -v spat="$AMP_SPATIAL_LINE" -v atmos="$AMP_ATMOS_LINE" '
        /^export AUDIO_EXTERNAL_AMP=/ { print ext; if (deva != "") print deva; next }
        /^export AUDIO_DEVA_PATCHED=/ { next }
        /^export AUDIO_SPATIAL=/ { if (spat != "") print spat; else print; next }
        /^export AUDIO_SPATIAL_ATMOS=/ { if (atmos != "") print atmos; else print; next }
        { print }
    ' "$H/carplay_startup.sh" > "$_tmp" && chmod 755 "$_tmp" && mv "$_tmp" "$H/carplay_startup.sh" || rm -f "$_tmp"
    echo "  preserved audio policy ($AMP_EXT_LINE; ${AMP_SPATIAL_LINE:-default})"
fi

# --- Step 5: Patch PF firewall profiles for uap0 (verified via pfctl -nf when available) ---
echo ""
echo "=== [5/6] Patching PF firewall profiles for uap0 ==="
for pf in /mnt/system/etc/pf.conf /mnt/system/etc/pf.ecm0.conf /mnt/system/etc/pf.mlan0.conf /mnt/system/etc/pf.ppp0.conf; do
    if [ -f "$pf" ]; then
        "$MP" -X heapsize=8M "$W/setup_wireless.py" patch_pf "$pf"
        if [ "$pf" = "/mnt/system/etc/pf.conf" ] && command -v pfctl >/dev/null 2>&1; then
            if ! pfctl -nf "$pf" >/dev/null 2>&1; then
                echo "  WARN pfctl -nf rejected $pf; restoring stock backup!"
                [ -f "$pf.carplay_wireless_stock" ] && mv -f "$pf.carplay_wireless_stock" "$pf"
            else
                echo "  pfctl -nf $pf: OK"
            fi
        fi
    fi
done

# --- Step 6: Auto-generate wireless_carplay.env (verified plaintext password + real primary MAC) ---
echo ""
echo "=== [6/6] Configuring wireless_carplay.env ==="
ENV_FILE="$H/wireless_carplay.env"
OLD_PASS=""
OLD_BT_MAC=""
OLD_DEV_ID=""
if [ -r "$ENV_FILE" ]; then
    OLD_PASS=$(. "$ENV_FILE" 2>/dev/null && printf '%s' "${MHI2Q_CP_PASSPHRASE:-}" || true)
    OLD_BT_MAC=$(. "$ENV_FILE" 2>/dev/null && printf '%s' "${MHI2Q_CP_BT_MAC:-}" || true)
    OLD_DEV_ID=$(. "$ENV_FILE" 2>/dev/null && printf '%s' "${MHI2Q_CP_DEVICE_ID:-}" || true)
fi

SSID=""
CHAN="11"
AP_IP=""
PASS=""
PASS_SRC="fallback"
if [ -r "$H/wireless_wifi_sync.sh" ]; then
    . "$H/wireless_wifi_sync.sh"
fi
if [ -r /tmp/uaputl.cfg ]; then
    SSID=$(_uap_cfg_get /tmp/uaputl.cfg SSID || true)
    CHAN=$(_uap_cfg_get /tmp/uaputl.cfg Channel || true)
    CHAN=${CHAN%%,*}
    case "$CHAN" in ''|*[!0-9]*|0) CHAN="11" ;; esac
    # Cryptographically verify plaintext AP password from persistence.sqlite against /tmp/uaputl.cfg PSK
    _verified_pass=""
    if [ -x "$H/mhi2q_ap_pass" ]; then
        _verified_pass=$("$H/mhi2q_ap_pass" /mnt/persist/var/fw/persistence.sqlite /tmp/uaputl.cfg "$OLD_PASS" 2>/dev/null || true)
    fi
    if [ -z "$_verified_pass" ]; then
        _verified_pass=$("$MP" -X heapsize=16M "$W/setup_wireless.py" read_ap_pass /mnt/persist/var/fw/persistence.sqlite /tmp/uaputl.cfg "$OLD_PASS" 2>/dev/null || true)
    fi
    if [ -n "$_verified_pass" ]; then
        PASS="$_verified_pass"
        PASS_SRC="persistence.sqlite(PBKDF2-verified)"
    fi
fi
if [ -z "$PASS" ]; then
    if [ -n "$OLD_PASS" ] && [ "${#OLD_PASS}" -ge 8 ] && [ "${#OLD_PASS}" -le 63 ]; then
        PASS="$OLD_PASS"
        PASS_SRC="existing-env"
    else
        # No verifiable password and no valid previous one: generate a random
        # 20-char hex passphrase (~80 bits from /dev/urandom). Never fall back
        # to a hardcoded/public PSK.
        PASS=$(od -An -v -N 10 -t x1 /dev/urandom 2>/dev/null | tr -d ' \n')
        if [ "${#PASS}" -lt 8 ]; then
            # Degraded entropy (no readable urandom): re-hash time + PID.
            _seed="$(date +%s 2>/dev/null)$$"
            PASS=$(printf '%s' "$_seed" | od -An -v -t x1 2>/dev/null | tr -d ' \n')
        fi
        if [ "${#PASS}" -lt 8 ]; then
            # Last resort (no od): epoch+PID digits; still not a published constant.
            PASS="$(date +%s 2>/dev/null)$$"
        fi
        if [ "${#PASS}" -lt 8 ]; then
            echo "  WARN: could not generate a random passphrase; leaving PASS empty"
        fi
        PASS_SRC="random-fallback"
    fi
fi
AP_IP=$(ifconfig uap0 2>/dev/null | awk '/inet /{print $2; exit}')
[ -n "$AP_IP" ] || AP_IP="192.168.1.1"
# Exact libairplay.so GetPrimaryMACAddress() match: first UP non-lo0/non-carplay0 interface MAC
DEV_MAC=$(_primary_if_mac | head -n 1 || true)
UAP_MAC=$(ifconfig uap0 2>/dev/null | awk '/address:/{print toupper($2); exit}')
if [ -z "$DEV_MAC" ]; then
    if [ -n "$OLD_DEV_ID" ] && [ "$OLD_DEV_ID" != "00:11:22:33:44:55" ]; then
        DEV_MAC="$OLD_DEV_ID"
    elif [ -n "$UAP_MAC" ]; then
        DEV_MAC="$UAP_MAC"
    else
        DEV_MAC="00:11:22:33:44:55"
    fi
fi
# Preserve real BT MAC if known; otherwise check sloginfo for local BT address, else uap0 MAC fallback
BT_MAC=""
if [ -n "$OLD_BT_MAC" ] && [ "$OLD_BT_MAC" != "00:11:22:33:44:55" ] && [ "$OLD_BT_MAC" != "$UAP_MAC" ]; then
    BT_MAC="$OLD_BT_MAC"
fi
if [ -z "$BT_MAC" ] && command -v sloginfo >/dev/null 2>&1; then
    BT_MAC=$(sloginfo 2>/dev/null | grep -iE 'local.*bd.?addr|bt.*addr|own.*bd' | sed -n 's/.*\([0-9a-fA-F][0-9a-fA-F]:[0-9a-fA-F][0-9a-fA-F]:[0-9a-fA-F][0-9a-fA-F]:[0-9a-fA-F][0-9a-fA-F]:[0-9a-fA-F][0-9a-fA-F]:[0-9a-fA-F][0-9a-fA-F]\).*/\1/p' | head -n 1 | awk '{print toupper($0)}' || true)
fi
if [ -z "$BT_MAC" ]; then
    BT_MAC="${UAP_MAC:-$DEV_MAC}"
fi

_sh_sq() { printf '%s\n' "$1" | sed "s/'/'\\\\''/g"; }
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
export MHI2Q_CP_MAINHIGH_RTCP=1
export MHI2Q_CP_MAINHIGH_RELAY=1
export MHI2Q_CP_WIFI_IAP2=1
export MHI2Q_CP_WIRELESS_ALT=1
export MHI2Q_CP_WIRELESS_HOOK=/mnt/app/root/hooks/libcarplay_wireless_stock210.so
export MHI2Q_CP_WIRELESS_APAC=/mnt/app/root/hooks/libcarplay_wireless_apac.so
export MHI2Q_CP_IE_MONITOR_SECONDS=0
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
rm -f "$H/disable_wireless"
echo "  generated $ENV_FILE (SSID=$SSID, CH=$CHAN, IP=$AP_IP, DEV=$DEV_MAC, BT=$BT_MAC, PASS=$PASS_SRC len=${#PASS})"

sync
echo "Flushing flash writes (10 s)..."
sleep "${CARPLAY_SAVE_WAIT:-10}"
sync
mount -ur /mnt/app    2>/dev/null || true
mount -ur /mnt/system 2>/dev/null || true

echo ""
echo "================================================================"
echo "  DONE (install). Disconnect iPhone and reboot the MMI."
echo "================================================================"
INSTEOF
chmod 755 "$INST/mod/custom.sh"

# 5. Write 1-click M.I.B. wireless uninstaller
cat > "$UNINST/mod/custom.sh" <<'UNINSTEOF'
#!/bin/sh
# Automatic M.I.B. uninstaller: cleanly stops wireless daemons, restores btstack,
# start-ap.sh, PF profiles, rc.local, removes wireless-kit files, and runs base uninstaller.
set -u
PATH=/proc/boot:/bin:/usr/bin:/usr/sbin:/sbin:/mnt/app/armle/bin:/mnt/app/armle/usr/bin:/mnt/app/armle/sbin:/mnt/app/armle/usr/sbin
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

H=/mnt/app/root/hooks
[ -d "$H" ] && : > "$H/disable_wireless" 2>/dev/null || true

# Stop wireless_runtime gracefully first (allows --clear-ie and mdnsd cleanup)
if command -v slay >/dev/null 2>&1; then
    slay -s SIGTERM wireless_runtime 2>/dev/null || true
    sleep 3
    slay -f wireless_dio_supervisor_bin mhi2q-wireless-daemon wireless_runtime 2>/dev/null || true
fi
# Kill any still-running wireless_dio_supervisor.sh / wireless_si_runtime.sh shell
for _spid in $(pidin arg 2>/dev/null | awk '/wireless_(dio_supervisor|si_runtime)\.sh/ && !/awk/{print $1}'); do
    kill -9 "$_spid" 2>/dev/null || true
done

SI_BIN=/mnt/app/eso/bin/apps/smartphone_integrator
if [ -f "$SI_BIN.carplay_wireless_stock" ]; then
    mv -f "$SI_BIN.carplay_wireless_stock" "$SI_BIN" && chmod 755 "$SI_BIN" && echo "  restored $SI_BIN"
fi
rm -rf /mnt/app/root/si-wireless 2>/dev/null || true

BT=/mnt/app/eso/bin/apps/btstack
if [ -f "$BT.carplay_stock" ]; then
    mv -f "$BT.carplay_stock" "$BT" && chmod 755 "$BT" && echo "  restored stock $BT"
fi
rm -rf /mnt/app/eso/bin/apps/wcp 2>/dev/null || true

START_AP=/mnt/app/eso/telephone/start-ap.sh
if [ -f "$START_AP.carplay_wireless_stock" ]; then
    mv -f "$START_AP.carplay_wireless_stock" "$START_AP" && chmod 755 "$START_AP" && echo "  restored stock $START_AP"
fi

for pf in /mnt/system/etc/pf.conf /mnt/system/etc/pf.ecm0.conf /mnt/system/etc/pf.mlan0.conf /mnt/system/etc/pf.ppp0.conf; do
    if [ -f "$pf.carplay_wireless_stock" ]; then
        mv -f "$pf.carplay_wireless_stock" "$pf" && chmod 644 "$pf" && echo "  restored $pf"
    fi
done

RC=/mnt/app/root/rc.local
if [ -f "$RC.carplay_wireless_stock" ]; then
    mv -f "$RC.carplay_wireless_stock" "$RC" && chmod 755 "$RC" && echo "  restored $RC"
fi

# Remove any leftover static mDNS route and runtime temp files
route -n delete -host 224.0.0.251 >/dev/null 2>&1 || true
rm -f /tmp/wireless_carplay_live.env /tmp/uaputl_wcp.cfg /tmp/mhi2q_wcp_boot /tmp/si-startup.log /tmp/si-stage1.pid /tmp/mhi2q_si_control.sock

for f in libcarplay_wireless_stock210.so libcarplay_wireless_apac.so libdio_receiver_bridge.so \
         mhi2q-wireless-daemon dio_owner_exec wireless_dio_supervisor_bin wireless_runtime \
         mhi2q_mdns_probe mhi2q_ap_pass si_control_client wireless_dio_supervisor.sh wireless_si_runtime.sh \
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
UNINSTEOF
chmod 755 "$UNINST/mod/custom.sh"

# 6. Validate shell syntax & LF line endings before zipping
for s in "$INST/mod/custom.sh" "$UNINST/mod/custom.sh" \
         "$INST/mod/wireless/hooks/carplay_startup.sh" \
         "$INST/mod/wireless/scripts/wireless_dio_supervisor.sh" \
         "$INST/mod/wireless/scripts/wireless_si_runtime.sh" \
         "$INST/mod/wireless/scripts/wireless_wifi_sync.sh"; do
    sh -n "$s"
    ! grep -q $'\r' "$s"
done
python3 -m py_compile "$INST/mod/wireless/setup_wireless.py"
rm -rf "$INST/mod/wireless/__pycache__"

# 7. Package into ZIP
(cd "$OUT" && zip -qr "luka-wireless-p5092-auto.zip" install_wireless_MoreIncredibleBash uninstall_wireless_MoreIncredibleBash)
echo "Packaged: $OUT/luka-wireless-p5092-auto.zip ($(stat -c%s "$OUT/luka-wireless-p5092-auto.zip") bytes)"
sha256sum "$OUT/luka-wireless-p5092-auto.zip"
