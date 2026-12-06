MIB2Q CarPlay for an existing M.I.B. SD card
============================================

1. Extract this ZIP and copy the carplay_wireless folder into the root of
   the M.I.B. SD card. Merge it with any existing carplay_wireless folder.
2. On a computer with Python 3.8 or newer, run the script on the card once to register
   the GEM menu. Example for drive J: on Windows:

       py -3 J:\carplay_wireless\setup_menu.py

   On macOS or Linux, use python3 with the path to setup_menu.py on the card.
   The script updates the M.I.B. launcher already on the card and saves the
   original beside it as *.esd.carplay-menu.bak.
3. Insert the card into SD1 and open M.I.B. > CarPlay_Wireless in GEM.

   1. Install    Install wired and wireless CarPlay where supported.
   2. Uninstall  Restore the stock software from installer backups.
   3. Logging    Save diagnostics in carplay_logs on the SD card.

Future updates can replace the files in carplay_wireless without registering
the menu again. Registration can also be run again safely. If you use the
legacy P5092 package, uninstall it and reboot the MMI before installing the
current release.
