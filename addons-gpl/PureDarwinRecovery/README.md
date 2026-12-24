# PureDarwin Recovery

The part of the installer that changes partitions and startup entries. It is
[Gravity Installer](https://github.com/GravityLinux/installer) 0.1.8 with PureDarwin's name and icon, and it is
GPL-2.0-only like the original. It is not made or supported by Gravity Linux, whose name and artwork stay theirs.

It runs in two places:

1. **In macOS**, as a program of its own that the [PureDarwin Installer](../../tools/j713/installer/README.md) starts
   and talks to over a pipe, one JSON object on each line. It makes room, adds the startup volume and the boot
   partition, and can remove them again. It shows no window there.
2. **In macOS Recovery**, where it copied itself to. It shows the window with the last step, which only Recovery may do:
   allowing PureDarwin to start.

## Files

| File | What it does |
|---|---|
| `build.sh` | Gets the exact commit, changes the names, builds the app, and puts its complete source inside it |
| `brand.py` | The changes. All of them are names, texts and icons, except that it only looks for its fonts in the app itself, and that a startup volume called PureDarwin is accepted like one called Gravity. Each changed file gets a line that says so |

    addons-gpl/PureDarwinRecovery/build.sh AppIcon.icns OUTPUT_FOLDER

`tools/j713/installer/build.sh` runs it. The first build fetches the source from GitHub into `~/.cache/puredarwin`.
`GRAVITY_INSTALLER_SRC` names a clone to use instead.

## A newer version

Change `version` and `commit` in `build.sh`. `brand.py` stops if a text it changes is no longer there exactly once, or
if a Gravity name is left. Then read what changed in how it treats the disk, and install and remove once on a Mac you
can restore. Version 0.1.8 is used because it is the one that has installed a MacBook Air M4.
