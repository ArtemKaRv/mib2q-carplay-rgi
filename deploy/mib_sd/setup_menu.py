#!/usr/bin/env python3
"""Register the packaged CarPlay submenu in the M.I.B. launchers on an SD card."""
import os
import re
import shutil
import tempfile
from pathlib import Path

LAUNCHERS = ("Launcher-sda0.esd", "Launcher-MHIG-sda0.esd")
ACTIONS = (("install", "Install"), ("uninstall", "Uninstall"), ("logging", "Logging"))

SCREEN = re.compile(rb"^[ \t]*screen[ \t]+([^ \t\r\n]+)[^\r\n]*(?:\r?\n|$)", re.M)
MOUNT = re.compile(rb'"(/(?:net/mmx/)?fs/[^/"\r\n]+)/esd/scripts/')
CARPLAY_ACTION = re.compile(
    rb'(?:[ \t]*\r?\n)*[ \t]*script[ \t]*\r?\n'
    rb'[ \t]+value[ \t]+sys[ \t]+1[ \t]+0x0100[ \t]+'
    rb'"[^"\r\n]+/(?:esd/scripts/carplay_(?:install|uninstall|logs|wired_install|wired_uninstall)'
    rb'|carplay_wireless/menu/(?:install|uninstall|logging))\.sh"[ \t]*\r?\n'
    rb'[ \t]+label[ \t]+"[^"\r\n]*"[ \t]*(?:\r?\n|$)'
)


def menu_block(mount, newline):
    lines = [b"screen CarPlay_Wireless =>M.I.B.<=\n"]
    for number, (command, label) in enumerate(ACTIONS, 1):
        path = mount.decode("ascii") + f"/carplay_wireless/menu/{command}.sh"
        lines.append(f'\nscript\n    value   sys 1 0x0100 "{path}"\n    label   "{number}. {label}"\n'.encode("ascii"))
    return b"".join(lines).replace(b"\n", newline)


def update_launcher(original):
    screens = list(SCREEN.finditer(original))
    root = next((match for match in screens if match[1] == b"=>M.I.B.<="), None)
    mount = MOUNT.search(original)
    if root is None or mount is None:
        raise ValueError("Unrecognized M.I.B. launcher")
    newline = b"\r\n" if root[0].endswith(b"\r\n") else b"\n"
    carplay = [index for index, match in enumerate(screens)
               if match[1].lower() == b"carplay_wireless"]
    if not carplay:
        separator = newline if original.endswith(b"\n") else newline * 2
        return original + separator + menu_block(mount[1], newline)
    if len(carplay) != 1:
        raise ValueError("Multiple CarPlay_Wireless submenus")
    index = carplay[0]
    header = screens[index]
    end = screens[index + 1].start() if index + 1 < len(screens) else len(original)
    cursor = header.end()
    while item := CARPLAY_ACTION.match(original, cursor, end):
        cursor = item.end()
    if any(line.strip() and not line.lstrip().startswith(b"#")
           for line in original[cursor:end].splitlines()):
        raise ValueError("CarPlay_Wireless contains unrecognized menu entries")
    return original[:header.start()] + menu_block(mount[1], newline) + original[cursor:]


def replace_launcher(path, content):
    backup = path.with_suffix(path.suffix + ".carplay-menu.bak")
    if not backup.exists():
        shutil.copy2(path, backup)
    with tempfile.NamedTemporaryFile(dir=path.parent, prefix=path.name + ".", delete=False) as out:
        temporary = Path(out.name)
        try:
            out.write(content)
            out.flush()
            os.fsync(out.fileno())
            out.close()
            shutil.copymode(path, temporary)
            os.replace(temporary, path)
        finally:
            temporary.unlink(missing_ok=True)


def register(app):
    if app.name != "carplay_wireless":
        raise ValueError("Copy the carplay_wireless folder to the M.I.B. SD card first")
    if not all((app / "menu" / f"{action}.sh").is_file() for action, _ in ACTIONS):
        raise ValueError("The release menu scripts are missing from carplay_wireless")
    launchers = [app.parent / "esd" / name for name in LAUNCHERS]
    edits = []
    for file in launchers:
        if file.is_file():
            original = file.read_bytes()
            try:
                edits.append((file, original, update_launcher(original)))
            except ValueError as error:
                raise ValueError(f"{file.name}: {error}") from error
    if not edits:
        raise ValueError("No M.I.B. SD launcher was found. Install M.I.B. on the card first.")
    for file, original, updated in edits:
        if updated != original:
            replace_launcher(file, updated)
        print(f"{file.name}: CarPlay_Wireless menu ready")


if __name__ == "__main__":
    try:
        register(Path(__file__).resolve().parent)
    except (OSError, ValueError) as error:
        raise SystemExit(str(error))
