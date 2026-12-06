#!/usr/bin/env python3
"""Package the production installer, uninstaller and GEM menu in one SD folder."""
import argparse
import shutil
import tempfile
from pathlib import Path

from zipfile import ZipFile, ZIP_DEFLATED

ROOT = Path(__file__).resolve().parents[1]
MENU = ROOT / "deploy/mib_sd"


def package(build, output):
    install = build / "install_MoreIncredibleBash" / "mod"
    uninstall = build / "uninstall_MoreIncredibleBash" / "mod"
    required = (
        install / "custom.sh",
        install / "carplay/root/mnt/app/root/hooks/altscreen_render",
        install / "carplay/wireless/manifest.json",
        install / "carplay/wireless/hooks/wireless-daemon",
        uninstall / "custom.sh",
    )
    for path in required:
        if not path.is_file():
            raise FileNotFoundError(f"Missing release payload: {path}. Run scripts/prepare_install.sh.")
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as temporary:
        staging = Path(temporary)
        app = staging / "carplay_wireless"
        app.mkdir()
        for name in ("README.txt", "setup_menu.py", "custom.sh"):
            shutil.copy2(MENU / name, app / name)
        menu = app / "menu"
        menu.mkdir()
        for action in ("install", "uninstall", "logging"):
            shutil.copy2(MENU / "menu_action.sh", menu / f"{action}.sh")
        for mod in (install, uninstall):
            shutil.copytree(mod, app / "release" / mod.parent.name / "mod")
        shutil.copytree(ROOT / "logging_MoreIncredibleBash" / "mod", app / "logging" / "mod")
        archive_path = staging / output.name
        with ZipFile(archive_path, "w", ZIP_DEFLATED) as archive:
            for path in sorted(app.rglob("*")):
                if path.is_file():
                    archive.write(path, path.relative_to(staging).as_posix())
        with ZipFile(archive_path) as archive:
            if damaged := archive.testzip():
                raise RuntimeError(f"Failed ZIP integrity check: {damaged}")
        archive_path.replace(output)
    print(output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build/install_wireless")
    parser.add_argument("--output", type=Path, default=ROOT / "dist/MIB2Q-CarPlay-SD.zip")
    args = parser.parse_args()
    package(args.build_dir, args.output)
