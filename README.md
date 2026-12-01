<div align="center">

# MHI2Q CarPlay · Virtual Cockpit & Native Wireless

**Full Apple CarPlay integration for Audi MHI2Q — Virtual Cockpit maps, 3D turn guidance, HUD, 5.1 Spatial Audio & UpMix, cluster calls, and experimental Native Wireless CarPlay.**

[![Build & Release](https://github.com/ArtemKaRv/mib2q-carplay-rgi/actions/workflows/build-and-release.yml/badge.svg)](https://github.com/ArtemKaRv/mib2q-carplay-rgi/actions/workflows/build-and-release.yml)
[![Platform](https://img.shields.io/badge/Platform-Audi%20MHI2Q%20(QNX%206.5%20ARMv7)-000000?style=flat&logo=audi&logoColor=white)](#compatibility)
[![Wireless](https://img.shields.io/badge/Wireless%20CarPlay-Experimental%20(P5092)-0A84FF?style=flat&logo=apple&logoColor=white)](#wireless-carplay)
[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg?style=flat)](LICENSE)

[Gallery](#-gallery) • [What's New](#-whats-new-in-this-fork) • [Compatibility](#-compatibility) • [Installation](#-installation) • [Wireless CarPlay](#-wireless-carplay) • [Settings](#%EF%B8%8F-carplay-settings) • [Docs](#-documentation)

</div>

---

> [!CAUTION]
> **Use at your own risk.** This mod modifies MMI system files. Always verify your exact firmware train before installing — **installing on older/unsupported firmware can leave the MMI stuck on the Audi logo**. Automatic backups (`.carplay-stock`) are created before every change, and a one-click uninstaller is included, but recovery is never guaranteed.

---

## ✨ What's New in This Fork

Built on top of [`luka-dev/mib2q-carplay-rgi`](https://github.com/luka-dev/mib2q-carplay-rgi) with focused stability, UX, and wireless upgrades:

| Area | Improvement |
| --- | --- |
| **Clean GPU AltScreen** | Removed PRISM waiting animation & watermark from `altscreen_render` — pure black waiting state with instant zero-delay takeover (0 ms waiting hold, no 30 FPS idle GPU draws) and zero-copy hardware OMX → Adreno 320 `EGLImage` presentation. |
| **MainHigh 102 UDP RTCP** | Added wrap-safe 16-bit RTP sequence tracking, immediate bounded `PT=213` NACK retransmission, `PT=214` AEAD unwrap, and `PT=212` NTP/RTP clock sync. |
| **Live MMI Wi-Fi Sync** | `wireless_wifi_sync.sh` tracks live `uap0` SSID, channel, IP, MAC, and hotspot passphrase in RAM (zero eMMC writes) with explicit QNX `PATH` handling, automatically waits while the hotspot is disabled (no `dio_manager` crash loop), and restarts the supervisor on changes. |
| **Connection & Recovery** | **Standalone `wireless_dio_supervisor`:** bounded peer-reachability monitoring on `uap0` after RFCOMM drops without disrupting active IP media, plus EU channels 1–13. **SI Stage-2 policy scaffolding:** `si_controller` / `TransportDevicePolicy` and opt-in orphan DIO reaping with a wired-priority guard. |
| **One-Click Auto-Installer & CI** | Automated M.I.B. installer (`install_wireless_MoreIncredibleBash`) with fixed `apps/sbin/beta/micropython` discovery + GitHub Actions CI & Release pipeline. |

---

## 🎨 Gallery

<table>
  <tr>
    <td align="center" width="50%">
      <img src="assets/gallery/vc_rs4_night_nav.jpeg" width="100%" /><br/>
      <sub><b>Virtual Cockpit — Sport Night Navigation</b></sub>
    </td>
    <td align="center" width="50%">
      <img src="assets/gallery/maneuver_demo.gif" width="100%" /><br/>
      <sub><b>3D Turn Arrows & Lane Guidance</b></sub>
    </td>
  </tr>
  <tr>
    <td align="center">
      <img src="assets/gallery/vc_day_nav.jpeg" width="100%" /><br/>
      <sub><b>Day Mode Cluster Map</b></sub>
    </td>
    <td align="center">
      <img src="assets/gallery/vc_night_nav.jpeg" width="100%" /><br/>
      <sub><b>Night Mode Cluster Map</b></sub>
    </td>
  </tr>
  <tr>
    <td align="center">
      <img src="assets/gallery/vc_full_map.jpeg" width="100%" /><br/>
      <sub><b>Expanded Full Map View</b></sub>
    </td>
    <td align="center">
      <img src="assets/gallery/vc_lane_guidance.jpeg" width="100%" /><br/>
      <sub><b>Lane Guidance & Distance Bar</b></sub>
    </td>
  </tr>
  <tr>
    <td align="center">
      <img src="assets/gallery/pdc_over_carplay.jpeg" width="100%" /><br/>
      <sub><b>PDC Overlay Beside CarPlay</b></sub>
    </td>
    <td align="center">
      <img src="assets/gallery/cover_art.jpeg" width="100%" /><br/>
      <sub><b>Album Art on Virtual Cockpit</b></sub>
    </td>
  </tr>
  <tr>
    <td align="center">
      <img src="assets/gallery/upmix_mmi_level.jpeg" width="100%" /><br/>
      <sub><b>5.1 CarPlay UpMix in MMI Sound Menu</b></sub>
    </td>
    <td align="center">
      <img src="assets/gallery/spatial_audio_now_playing.jpeg" width="100%" /><br/>
      <sub><b>Apple Music Spatial Audio (5.1)</b></sub>
    </td>
  </tr>
  <tr>
    <td align="center">
      <img src="assets/gallery/IMG_6302.jpeg" width="100%" /><br/>
      <sub><b>Head-Up Display — Turn Guidance</b></sub>
    </td>
    <td align="center">
      <img src="assets/gallery/IMG_0599.jpeg" width="100%" /><br/>
      <sub><b>Head-Up Display — Lane Info</b></sub>
    </td>
  </tr>
</table>

<details>
<summary><b>📞 Virtual Cockpit Phone Tab Screenshots (Calls, Recents, Favorites)</b></summary>
<br/>
<p align="center">
  <img src="assets/gallery/vc_incoming_call.jpeg" width="31%" />
  <img src="assets/gallery/vc_call_list.jpeg" width="28%" />
  <img src="assets/gallery/vc_phone_favorites.jpeg" width="33%" />
</p>
</details>

---

## 🚀 Key Features

- **🗺️ Virtual Cockpit & HUD** — Full CarPlay map behind the steering wheel (Classic, Sport, Expanded views, `VIEW` toggle, steering-wheel zoom), 3D turn arrows, roundabout exits, lane guidance, scrolling road names, ETA toggle (`OK` roller), and HUD projection.
- **🔊 5.1 Surround & Spatial Audio** — Native 5.1 Spatial Audio / Dolby Atmos for Apple Music and real-time stereo **UpMix** (`Off / Normal / Intense`) for Spotify / YouTube Music on external MOST amplifiers (**B&O / Bose**). Automatically falls back to stereo on internal amplifiers.
- **📞 Cluster Calls & Controls** — Incoming/active calls, timer, recents, favorites, and keypad on the VC phone tab; MMI touchpad swipe navigation; short-press Siri on steering wheel; optional console shortcuts (`NAV/MAP`, `MEDIA`, `TEL`, `RADIO`); non-blocking front PDC overlay; vehicle telemetry (speed, fuel range, outside temp) sent to iPhone.
- **📡 Native Wireless CarPlay *(Experimental, P5092)*** — Uses the head unit's built-in Wi-Fi hotspot (`uap0`) + grafted `btstack` without external dongles. Includes live Wi-Fi parameter sync, MainHigh 102 RTCP control, and RFCOMM recovery.

---

## ✅ Compatibility

> [!WARNING]
> **Update your MMI firmware before installing.** The installer does **not** update firmware. If it warns about an unverified train, stop immediately. Stuck on the Audi logo? See the [recovery guide](https://github.com/luka-dev/mib2q-carplay-rgi/issues/24#issuecomment-5849641990).

| Region | Verified MMI Software Versions | Wired + VC/HUD | 5.1 Spatial / UpMix | Wireless *(Exp.)* |
| :--- | :--- | :---: | :---: | :---: |
| **ER** — Europe / RoW | `MHI2Q_ER_AUG22_P5092`, `MHI2Q_ER_AUG22_P5152` | ✅ | ✅ *(B&O / Bose)* | ✅ *(P5092)* |
| **US** — North America | `MHI2Q_US_AUG22_P5087`, `MHI2Q_US_AUG22_P5145` | ✅ | ✅ *(B&O / Bose)* | 🧪 |
| **JP** — Japan | `MHI2Q_JP_AUG22_P1017` | ✅ | ✅ *(B&O / Bose)* | — |
| **CN** — China | `MHI2Q_CN_AUG22_K1004`, `MHI2Q_CN_AUG22_P1404` | ✅ | UpMix only | — |

**Prerequisites:**
- **Audi MHI2Q** unit + **Audi Virtual Cockpit** (analog clusters are not supported).
- Working SD card with [**M.I.B. (More Incredible Bash)**](https://github.com/Mr-MIBonk/M.I.B._More-Incredible-Bash) and access to the **Green Engineering Menu (GEM)**.
- Uninstall any other CarPlay cluster mods (MIBSI, mibr, CarPlay-AltScreen) first. Upgrading directly over stock `luka-dev` is supported.

---

## 📦 Installation

Download the prepared package from the [Releases](https://github.com/ArtemKaRv/mib2q-carplay-rgi/releases) page (**Assets** section — do not use *Source code*):
- `mib2q-carplay-clean-*.zip` — Wired CarPlay + VC/HUD + 5.1 Audio (no watermark/PRISM).
- `mib2q-wireless-p5092-auto-*.zip` — Everything above **+ Native Wireless CarPlay** for `P5092_MU1329`.

### Step-by-Step (M.I.B. SD Card)

1. **Extract** the archive and copy the `mod/` folder to the **root** of your M.I.B. SD card (merge/replace if prompted):
   ```text
   M.I.B. SD card/
   ├── apps/                 # existing M.I.B. folder (contains apps/sbin/beta/micropython)
   ├── esd/                  # existing M.I.B. folder
   └── mod/
       ├── custom.sh         # must be directly inside mod/
       ├── command.sh
       └── ...
   ```
2. **Disconnect your iPhone** and insert the card into **SD1**.
3. Open **GEM** ([key combinations](https://github.com/Mr-MIBonk/M.I.B._More-Incredible-Bash/wiki/%22hidden-menus%22---key-combinations)) → **m.i.b. → Advanced Settings → Run Custom Script** *(or **Run individual script** on older M.I.B.)*.
4. Wait until you see `DONE!` (includes a 20 s sync wait — do **not** pull power or SD1 early).
5. **Reboot the MMI** with the iPhone still disconnected, then reconnect once fully booted.

---

## 📡 Wireless CarPlay

For `mib2q-wireless-p5092-auto-*.zip`:

- **Before installing (or anytime after):** enable the **Wi-Fi Hotspot** in MMI settings (`Connection Manager → Wi-Fi`).
- **Automatic live Wi-Fi sync:** `wireless_dio_supervisor.sh` reads your live `SSID`, `Channel`, `IP`, `MAC`, and hotspot passphrase (falling back to `11-qq-AA` if unreadable) directly in RAM — changing Wi-Fi settings in the MMI automatically restarts the supervisor with the updated credentials without rebooting or writing to eMMC.
- **Safe instant disable:** create `/mnt/app/root/hooks/disable_wireless` to pause wireless CarPlay while keeping wired CarPlay active.
- **Logs:** `/tmp/wireless_carplay.log`.

> [!NOTE]
> **Bluetooth MAC (`MHI2Q_CP_BT_MAC`):** In `/mnt/app/root/hooks/wireless_carplay.env`, the installer defaults `MHI2Q_CP_BT_MAC` to the `uap0` MAC. On Marvell SD8787 hardware, the unit's real Bluetooth MAC may differ — if the iPhone does not automatically associate with the Wi-Fi hotspot after BT pairing, check the real BT MAC and update `MHI2Q_CP_BT_MAC` in `/mnt/app/root/hooks/wireless_carplay.env`.

<details>
<summary><b>🔄 Uninstall / Rollback to Stock</b></summary>
<br/>

1. Disconnect your iPhone.
2. Copy `mod/` from `uninstall_MoreIncredibleBash` (or `uninstall_wireless_MoreIncredibleBash`) to the root of your M.I.B. SD card.
3. Run **m.i.b. → Advanced Settings → Run Custom Script** in GEM.
4. Wait for `DONE (uninstall)` and reboot the MMI.

All backed-up stock files (`.carplay-stock` / `.carplay_wireless_stock`) are restored atomically.
</details>

---

## ⚙️ CarPlay Settings

Available anytime in **Main Menu → Settings → Connection manager → Audi smartphone interface → (push knob right) → CarPlay settings**:

| Setting | Options | Takes Effect |
| :--- | :--- | :--- |
| **Spatial Audio** | `On` / `Off` *(external amp required)* | Reconnect iPhone |
| **UpMix** | `Off` / `Normal` / `Intense` *(external amp required)* | Immediately |
| **Maps on Cluster** | `On` / `Off` | Reconnect iPhone |
| **Maneuver Cards Position** | `Left` / `Center` / `Right` | Reconnect iPhone |
| **Route Guidance** | `On` / `Off` | Immediately |
| **Map Cards during Guidance** | `Hidden` / `Shown` | Immediately |
| **Guidance Maneuver Preview** | `Always next maneuver` / `Follow road when far` | Immediately |
| **Console Keys Open CarPlay** | `Off` / `On` (`NAV/MAP`, `MEDIA`, `TEL`, `RADIO`) | Immediately |

---

## 🛠️ Build, CI & Troubleshooting

<details>
<summary><b>🔧 Building from Source & GitHub Actions CI</b></summary>
<br/>

- **CI Pipeline (`.github/workflows/build-and-release.yml`)**: runs shell syntax/LF checks, C host unit tests (`test_mainhigh_rtcp`, `test_si_controller`, `test_si_policy`), 63 Rust daemon tests, and JDK 8 HMI builds on every push/PR. Pushing a `v*` tag or running `workflow_dispatch` builds QNX ARMv7 binaries and publishes a GitHub Release with `SHA256SUMS.txt`.
- **Local build guides:** see [`docs/build-and-deploy/BUILD_SYSTEM.md`](docs/build-and-deploy/BUILD_SYSTEM.md) and [`docs/build-and-deploy/DEPLOY_AND_RELEASE.md`](docs/build-and-deploy/DEPLOY_AND_RELEASE.md).
</details>

<details>
<summary><b>📝 Collecting Diagnostic Logs via M.I.B.</b></summary>
<br/>

1. Copy `mod/` from `logging_MoreIncredibleBash/` to the root of your M.I.B. SD card.
2. Run **Run Custom Script** in GEM to enable verbose logging.
3. Reconnect iPhone and reproduce the issue.
4. Run the logging script again **before rebooting the MMI**, then attach the newest folder in `carplay_logs/` on the SD card.
</details>

---

## 📚 Documentation

| Topic | Guide |
| :--- | :--- |
| System architecture & known pitfalls | [Architecture](docs/reference/ARCHITECTURE.md) · [Landmines](docs/LANDMINES.md) |
| Audio, 5.1 Spatial & amplifiers | [Audio](docs/audio/README.md) · [ODIS Amp Mapping](docs/audio/ODIS_AMP_MAPPING.md) |
| Virtual Cockpit, RGI, HUD & calls | [Cluster & RGI](docs/cluster-and-rgi/README.md) · [Third-party Nav Apps](docs/cluster-and-rgi/THIRD_PARTY_NAV_APPS.md) |
| AltScreen & 30 fps video pipeline | [AltScreen & Video](docs/altscreen-and-video/README.md) |
| USB reconnection & diagnostics | [Connect & USB](docs/connect-and-usb/README.md) |
| Build system & release layout | [Build & Deploy](docs/build-and-deploy/README.md) |

---

## 📄 License & Credits

Licensed under **GNU General Public License v3.0 or later** ([LICENSE](LICENSE)). Third-party notices are listed in [NOTICE.md](NOTICE.md).

Built on the work of [**luka-dev/mib2q-carplay-rgi**](https://github.com/luka-dev/mib2q-carplay-rgi) and the MIB2/MHI2Q community:
[EthanArbuckle](https://github.com/EthanArbuckle/iPhone18-3_26.1_23B85_Restore) · [adi961](https://github.com/adi961/mib2-android-auto-vc) · [OneB1t](https://github.com/OneB1t/VcMOSTRenderMqb) · [@fifthBro](https://t.me/fifthBro) · [xPaiiN](https://github.com/xPaiiN) · [Matze89x](https://github.com/Matze89x) · [chefranov](https://github.com/chefranov) · and every contributor & tester.
