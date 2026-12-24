# PureDarwin on Apple Silicon Macs

[PureDarwin](https://github.com/PureDarwin/PureDarwin) is an open source system built from Darwin, the core of
macOS. This unofficial fork makes it start on Apple silicon Macs, next to macOS, from about 6 GB of the internal
SSD. It begins with one Mac: the 13-inch MacBook Air with M4.

![The PureDarwin desktop with a Terminal window](docs/images/desktop.png)

*The desktop at the MacBook Air's resolution, here in an emulator.*

**This is an experiment, not a system for daily use.** It shares the disk with macOS, so have a backup.

[What works](docs/STATUS.md) | [Add your Mac](docs/ADD-A-MAC.md) | [Install](#install) | [Report a problem](https://github.com/vgs499p/puredarwin-m4/issues/new?template=j713.yml)

## What works

<!-- status: written by macs/status.py -->
| Mac | Chip | Works | Last tried |
|---|---|---|---|
| [MacBook Air, 13-inch, M4 (2025)](docs/STATUS.md#j713) | M4 (T8132) | 14 of 26 | v36, 2026-12-24 |

On the MacBook Air, 13-inch, M4 (2025):

**:white_check_mark: Works**

- Starting from the SSD to the desktop
- All CPU cores
- Restart
- Shut Down
- Clock
- Keyboard
- Trackpad or mouse
- SSD
- Battery level
- Caps Lock light and keyboard backlight
- Built-in screen at full resolution
- Wi-Fi
- USB 2 devices and charging a phone
- Firefox

**:warning: Partly**

- GPU
- Desktop speed
- Updates that keep your files

**:x: Not yet**

- Sleep
- Touch ID
- Camera
- Speakers, microphone, headphones
- Screen brightness
- External screens
- Bluetooth
- USB 3 and Thunderbolt speeds

**:grey_question: Nobody has tried**

- Installer app for macOS
<!-- end of status -->

The [status page](docs/STATUS.md) has the notes and the day each thing was first seen working.

## Your Mac is not in the list?

It does not start there yet, and nobody has said how far away it is. You can help in two ways:

1. **Without writing code.** Run one script in macOS and open a pull request, or an issue, with the file it writes.
   It changes nothing and leaves out serial numbers:

       python3 macs/report.py --save

2. **With code.** [Add your Mac](docs/ADD-A-MAC.md) goes through it step by step: what to change, in which order to
   switch the drivers on, and what the pull request needs. The other M4 Macs are the closest.

## Install

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/installer-dark.png">
  <img alt="The installer app: install, finish in Recovery, use PureDarwin" src="docs/images/installer.png" width="420">
</picture>

**There is nothing to download yet.** Whether a finished build may be given to others is not settled, because it
combines code under several licences. Until then you build it yourself, which takes a while:

1. Install [Nix](https://nixos.org/download/) and e2fsprogs (`brew install e2fsprogs`), and have about 14 GB free after
   building.
2. Build the parts and put them in a release folder, as [tools/j713](tools/j713/README.md#build-a-release) describes.
3. Build the installer app with `tools/j713/installer/build.sh`, open it and press **Install**. It makes room next to
   macOS, adds PureDarwin and says what to do next.
4. Shut down, hold the power button and choose PureDarwin. A window in Recovery does the last step.

From then on the Mac starts PureDarwin. Hold the power button when you turn it on to choose macOS. The app also updates,
repairs and removes PureDarwin and saves its logs. Removing it gives the space back to macOS.

## Where things are

| Folder | What is in it |
|---|---|
| [macs](macs) | One file for each Mac: what works, and what is inside it |
| [docs](docs) | The status page, the guide for new Macs, and [PureDarwin's own front page](docs/PUREDARWIN.md) |
| [tools/j713](tools/j713/README.md) | The installer and tests for the MacBook Air M4 |
| [src/Kernel/Extensions](src/Kernel/Extensions) | The drivers; the ones for Macs start with `PDApple` |
| [nix](nix) | How everything is built, and the changes to the boot loader (`j713-loader*.patch`) |
| [addons-gpl](addons-gpl) | GPU code and the part of the installer that runs in Recovery, both from Gravity Linux, kept apart because of their licence |

## Contributing

Start with [the port's rules](tools/j713/CONTRIBUTING.md). They are short: where code may come from, what must never
be uploaded, and how to be careful with other people's disks. Anything that is not about Macs belongs in
[PureDarwin](https://github.com/PureDarwin/PureDarwin) itself.

## Credit and licences

Almost everything here is [PureDarwin](https://github.com/PureDarwin/PureDarwin)'s work, at its commit `cc8e0b46`: the
kernel port, the frameworks, the desktop and the build. New in this fork are the Mac drivers, the boot loader changes,
the installer app and these pages. They were written with AI assistance.

Hardware facts come from [Asahi Linux](https://asahilinux.org) and [Gravity Linux](https://gravitylinux.org), and m1n1
starts it all. The part of the installer that changes partitions and finishes in Recovery is a changed
[Gravity Installer](https://github.com/GravityLinux/installer); Gravity Linux does not make or support this version. The installer app and the status page take their idea, not their code, from
[Aurora Silicon](https://github.com/aurora-silicon).

Each file states its own licence. [LICENSING.md](tools/j713/LICENSING.md) says where the new files came from, and
[NOTICE](NOTICE) lists the projects PureDarwin builds on. This project is not connected to Apple.
