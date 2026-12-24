# PureDarwin Installer for macOS

A Mac app that installs, updates, repairs and removes PureDarwin on the 13-inch MacBook Air with M4, and saves its boot
logs. It does everything that macOS can do. One last step happens in macOS Recovery.

    tools/j713/installer/build.sh          # out-j713/PureDarwin Installer.app
    tools/j713/installer/test.sh           # no root, no disks; a folder as argument gets pictures

Apple's command line tools are enough, Xcode is not needed. The app has no Developer ID signature, so
macOS blocks a copy that came through a browser. One fetched with `curl` opens.

## How it works

| Step | Where | Done by |
|---|---|---|
| Shrink macOS, add the startup volume and the boot partition | macOS | [PureDarwin Recovery](../../../addons-gpl/PureDarwinRecovery/README.md), a separate program inside the app, made from Gravity Installer |
| Add and fill PureDarwin's partition, add this Mac's Wi-Fi and trackpad firmware | macOS | [`pdm4.py finish`](../pdm4.py) |
| Allow PureDarwin to start | Recovery | PureDarwin Recovery again, with its own window |

![PureDarwin Recovery's window: one last step](../../../docs/images/recovery.png)

Remove goes the other way: `pdm4.py remove` erases PureDarwin's partition and, from the marker on the disk, names the
installation that was PureDarwin's. PureDarwin Recovery then removes that one and gives its space back to macOS.

The app itself has no disk code. It shows what `pdm4.py status --json` and PureDarwin Recovery's `inspect` say, and
starts those two programs.

## The password

Install and Remove ask for the Mac's password in the app, because Apple's startup tools want the password itself. It goes
to PureDarwin Recovery and `sudo` through pipes. It is never an argument, in the environment, in a file or in the log.
Update, Repair and Reinstall use macOS's own password window, and there the app never sees it.

## Getting a release

**Download** runs `pdm4.py download`. It reads [releases.json](../releases.json) from this repository, takes the first
release for this Mac, and downloads its one file from GitHub to `~/Library/Application Support/PureDarwin Installer`. If the
download stops, the next try goes on from there. The file must have the SHA-256 in the list. Older releases stay in that
folder until you delete them.

**Choose** takes a folder made by `pdm4.py release` instead.

Either way `release.json` in the folder lists every file with its SHA-256, and all of them are checked before anything is
written. No Apple firmware is in it. There is no signature yet: whoever can change this repository can change what the
app installs.

## Limits

* Installing needs about 14 GB free in macOS, 3 GB more for the download, an internet connection (a part of macOS comes from Apple),
  `/usr/bin/python3` (Apple's command line tools) and e2fsprogs (`brew install e2fsprogs`).
* A new desktop needs Reinstall, which erases PureDarwin's partition. Update keeps it, but only changes the kernel and
  the other boot files.
* The steps as root run the copies inside the app, which the user's own programs can change,
  as with any script started with `sudo` from a home folder. A public version needs a signed helper.
