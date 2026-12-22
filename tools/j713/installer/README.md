# PureDarwin Installer for macOS

A Mac app around [`pdm4.py`](../pdm4.py) for the 13-inch MacBook Air with M4. It installs, updates,
repairs and reinstalls PureDarwin and saves its boot logs.

    tools/j713/installer/build.sh          # out-j713/PureDarwin Installer.app
    tools/j713/installer/test.sh           # no root, no disks; a folder as argument gets pictures

Apple's command line tools are enough, Xcode is not needed. The app is signed for this Mac only: to give
it to others it needs a Developer ID signature and notarization.

## How it works

1. It opens Gravity Installer with PureDarwin's package. That shrinks macOS and adds the startup entry
   and the boot partition.
2. `pdm4.py finish` adds the root partition, fills it, adds this Mac's own Wi-Fi and trackpad firmware
   and points the boot files at the new root.

The app has no disk code. It reads `pdm4.py status --json` and runs the tool's commands. The ones that
write run as root, through macOS's own password window; the app never sees the password.

## Release folders

The app installs from a folder made by `pdm4.py release`, which lists every file with its SHA-256 in
`release.json`. All of them are checked before anything is written. No Apple firmware is in it. The
folder is not signed yet, so the checksums catch damage, not somebody who changed the files on purpose.

## Limits

* It needs `/usr/bin/python3` (Apple's command line tools) and e2fsprogs (`brew install e2fsprogs`).
* It does not download releases: there are none to publish until the licensing of a build is settled.
* It does not remove PureDarwin yet.
* The steps as root run the copy of `pdm4.py` inside the app, which the user's own programs can change,
  as with any script started with `sudo` from a home folder. A public version needs a signed helper.
