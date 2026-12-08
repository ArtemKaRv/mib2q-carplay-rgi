#!/usr/bin/env python3
"""Exercise the SD ZIP and menu registration without touching a real card."""
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ROOT_SCREEN = b"screen   =>M.I.B.<= main\r\n"
MIB = ROOT_SCREEN + b'\r\nscript\r\n    value   sys 1 0x0100 "/net/mmx/fs/sda0/esd/scripts/gpl.sh"\r\n    label   "GPL License"\r\n'
TAIL = b'\r\n# Unrelated screen\r\nscreen config =>M.I.B.<=\r\n\r\nkeyValue\r\n    label "Keep me"\r\n'
LEGACY = b"\nscreen CarPlay_Wireless =>M.I.B.<=\n" + b"".join(
    f'\nscript\n    value   sys 1 0x0100 "/net/mmx/fs/sda0/esd/scripts/carplay_{action}.sh"\n    label   "{action}"\n'.encode()
    for action in ("install", "logs", "uninstall", "wired_install", "wired_uninstall")
)


class MenuPackageTest(unittest.TestCase):
    def test_zip_and_menu_registration(self):
        with tempfile.TemporaryDirectory() as temporary:
            work = Path(temporary)
            build = work / "build"
            install = build / "install_MoreIncredibleBash" / "mod"
            uninstall = build / "uninstall_MoreIncredibleBash" / "mod"
            for path in (
                install / "custom.sh",
                install / "carplay/root/mnt/app/root/hooks/altscreen_render",
                install / "carplay/wireless/manifest.json",
                install / "carplay/wireless/hooks/wireless-daemon",
                uninstall / "custom.sh",
            ):
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text("payload\n")
            bundle = work / "MIB2Q-CarPlay-SD.zip"
            subprocess.run(
                [sys.executable, ROOT / "scripts/package_mib_sd.py",
                 "--build-dir", build, "--output", bundle], check=True, capture_output=True
            )
            sd = work / "sd"
            with zipfile.ZipFile(bundle) as archive:
                self.assertIsNone(archive.testzip())
                self.assertEqual({Path(name).parts[0] for name in archive.namelist()}, {"carplay_wireless"})
                archive.extractall(sd)
            app = sd / "carplay_wireless"
            self.assertEqual(
                (app / "release/install_MoreIncredibleBash/mod/carplay/wireless/hooks/wireless-daemon").read_text(),
                "payload\n",
            )
            self.assertTrue((app / "release/uninstall_MoreIncredibleBash/mod/custom.sh").is_file())
            self.assertTrue((app / "logging/mod/custom.sh").is_file())
            esd = sd / "esd"
            esd.mkdir()
            originals = {
                esd / "Launcher-sda0.esd": MIB + LEGACY + TAIL,
                esd / "Launcher-MHIG-sda0.esd": MIB + TAIL,
            }
            for path, content in originals.items():
                path.write_bytes(content)
            command = [sys.executable, app / "setup_menu.py"]
            subprocess.run(command, check=True, capture_output=True)
            updated = {path: path.read_bytes() for path in originals}
            for path, content in updated.items():
                self.assertTrue(content.startswith(MIB))
                self.assertIn(TAIL, content)
                self.assertEqual(content.count(b"screen CarPlay_Wireless"), 1)
                self.assertNotIn(b"/esd/scripts/carplay_", content)
                section = content.split(b"screen CarPlay_Wireless", 1)[1].split(b"screen ", 1)[0]
                self.assertEqual(section.count(b"\nscript\r\n"), 3)
                names = ("1. Install", "2. Uninstall", "3. Logging")
                positions = [section.index(f'label   "{name}"'.encode()) for name in names]
                self.assertEqual(positions, sorted(positions))
                self.assertEqual(path.with_suffix(".esd.carplay-menu.bak").read_bytes(), originals[path])
            subprocess.run(command, check=True, capture_output=True)
            self.assertEqual({path: path.read_bytes() for path in originals}, updated)

            # Plan both launcher updates first. A customized conflicting submenu
            # must leave the other launcher alone, too.
            valid, conflict = originals
            valid.write_bytes(originals[valid])
            conflict.write_bytes(MIB + b"\nscreen CarPlay_Wireless =>M.I.B.<=\nkeyValue\n")
            result = subprocess.run(command, capture_output=True, text=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("unrecognized menu entries", result.stderr)
            self.assertEqual(valid.read_bytes(), originals[valid])


if __name__ == "__main__":
    unittest.main()
