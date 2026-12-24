# PureDarwin on newer Apple silicon Macs

**A free desktop system built on Darwin, the open source core of macOS, running on real Macs next to macOS.**

![The PureDarwin desktop with a Terminal window](docs/images/desktop.png)

*The desktop at a MacBook Air's resolution, here in an emulator.*

[What works](docs/STATUS.md) | [Add your Mac](docs/ADD-A-MAC.md) | [Install](#install) | [Questions](#questions) | [Report a problem](https://github.com/vgs499p/puredarwin-silicon/issues/new/choose)

This is an **unofficial fork** of [PureDarwin](https://github.com/PureDarwin/PureDarwin). It is not made or supported by
the PureDarwin project or by Apple. PureDarwin made the system. This fork adds what a newer Mac needs: a way to start,
drivers, and an installer.

> [!WARNING]
> This is an experiment, not a system for daily use. It shares the disk with macOS, so have a backup.

## What works

The goal is every newer Apple silicon Mac. It has to start somewhere, and today it runs on one:

<!-- status: written by macs/status.py -->
| Mac | Chip | Works | Last tried |
|---|---|---|---|
| [MacBook Air, 13-inch, M4 (2025)](docs/STATUS.md#j713) | M4 (T8132) | 14 of 26 | v36, 2026-12-24 |

On the MacBook Air, 13-inch, M4 (2025):

| | |
|---|---|
| :white_check_mark:&nbsp;**Works** | Starting from the SSD to the desktop / All CPU cores / Restart / Shut Down / Clock / Keyboard / Trackpad or mouse / SSD / Battery level / Caps Lock light and keyboard backlight / Built-in screen at full resolution / Wi-Fi / USB 2 devices and charging a phone / Firefox |
| :warning:&nbsp;**Partly** | GPU / Desktop speed / Updates that keep your files |
| :x:&nbsp;**Not&nbsp;yet** | Sleep / Touch ID / Camera / Speakers, microphone, headphones / Screen brightness / External screens / Bluetooth / USB 3 and Thunderbolt speeds |
| :grey_question:&nbsp;**Nobody&nbsp;has&nbsp;tried** | Installer app for macOS |
<!-- end of status -->

[The status page](docs/STATUS.md) has the notes and the day each thing was first seen working. Only what somebody saw on
the Mac itself counts.

## Your Mac is not in the list?

Then it does not start there yet, and you can change that:

- **Without writing code.** Run this in macOS. It changes nothing on your Mac, leaves out serial
  numbers, and writes one file about what is inside. Open a pull request with it, or paste it into
  [an issue](https://github.com/vgs499p/puredarwin-silicon/issues/new?template=new-mac.yml).

      python3 macs/report.py --save

- **With code.** [Add your Mac](docs/ADD-A-MAC.md) goes step by step through what to change, in which order to switch the
  drivers on, and what the pull request needs. Macs with the same chip as one in the list are the closest.

## Install

<!-- the picture is made by tools/j713/installer/test.sh -->
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/installer-dark.png">
  <img alt="The installer app: install, finish in Recovery, use PureDarwin" src="docs/images/installer.png" width="420">
</picture>

**There is nothing to download yet**, and the installer app has not been tried on a real disk yet, only in tests. To try it on
a Mac from the list, build it yourself. The first build can take hours:

1. Install [Nix](https://nixos.org/download/) and e2fsprogs (`brew install e2fsprogs`), and have about 14 GB free after
   building.
2. Build PureDarwin and put it in a release folder, as [Build a release](tools/j713/README.md#build-a-release) describes.
3. Build the installer app with `tools/j713/installer/build.sh`, open it and press **Install**. It makes room next to
   macOS and adds PureDarwin.
4. Shut down, hold the power button and choose PureDarwin. A window in Recovery does the last step.

The same app updates, repairs and removes PureDarwin and saves its logs.

## Questions

**Does it replace macOS?** No. It gets its own part of the disk, about 6 GB. After installing, the Mac starts PureDarwin by
default. Hold the power button when you turn it on to choose macOS.

**Can I remove it?** Yes, with **Remove** in the installer app. That gives the space back to macOS.

**Why is there no download?** A finished build combines code under several licences. Which build may be given to others is
still being worked out, most of all for the GPU.

**Is there anything from Apple in here?** Only source code that Apple published under its open source licence. Firmware for
Wi-Fi and the trackpad is copied from your own macOS when you install, and is never in this repository.

**Does it run macOS apps?** Some. See [PureDarwin's own page](docs/PUREDARWIN.md) for what the system can do.

## Contributing

Start with [the rules](tools/j713/CONTRIBUTING.md). They are short: where code may come from, what must never be uploaded,
and how to be careful with other people's disks. Anything that is not about Macs belongs in
[PureDarwin](https://github.com/PureDarwin/PureDarwin) itself.

| Folder | What is in it |
|---|---|
| [macs](macs) | One file for each Mac: what works, and what is inside it |
| [docs](docs) | The status page, the guide for new Macs, and [PureDarwin's own front page](docs/PUREDARWIN.md) |
| [tools/j713](tools/j713/README.md) | The installer, and tests for the first Mac, whose board is called J713 |
| [src/Kernel/Extensions](src/Kernel/Extensions) | The drivers; the ones for Macs start with `PDApple` |
| [nix](nix) | How everything is built, and the changes to the boot loader (`j713-loader*.patch`) |
| [addons-gpl](addons-gpl) | GPU code and the part of the installer that runs in Recovery, both from Gravity Linux, kept apart because of their licence |

## Credit and licences

**From PureDarwin**, at its commit `cc8e0b46`: almost everything here. The kernel port, the frameworks, the desktop, the
apps and the build.

**New in this fork:** the Mac drivers, the boot loader changes, the sharp desktop on high resolution screens, the installer
app and these pages. They were written with AI assistance.

**From others:** hardware facts from [Asahi Linux](https://asahilinux.org) and [Gravity Linux](https://gravitylinux.org).
[m1n1](https://github.com/AsahiLinux/m1n1) starts it all. The part of the installer that changes partitions and finishes in
Recovery is a changed [Gravity Installer](https://github.com/GravityLinux/installer). Gravity Linux does not make or support
this version.

Each file states its own licence; there is not one for everything. [LICENSING.md](tools/j713/LICENSING.md) says where the
new files came from, and [NOTICE](NOTICE) lists the projects PureDarwin builds on. Apple, Mac, MacBook Air and macOS are
trademarks of Apple Inc. They are used here only to say which computers this runs on.
