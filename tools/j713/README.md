# PureDarwin on the 13-inch MacBook Air M4 (J713, T8132)

Experimental. [The status page](../../docs/STATUS.md) says what works.

The easiest way to install is the [Mac app](installer/README.md). The rest of this page is the command
line tool it uses. To change something, read [CONTRIBUTING.md](CONTRIBUTING.md) first.

## Layout

| Partition | Size | Contents |
|---|---|---|
| startup volume (APFS) | 2.5 GB | m1n1's first stage and a small macOS Recovery |
| EFI System Partition | 0.6 GB | m1n1's second stage (m1n1, U-Boot, device tree), xnu-loader, kernel collection, RAM disk, log files |
| root (ext4) | the rest of what you choose, at least 1.8 GB | PureDarwin |

The first two are made by [PureDarwin Recovery](../../addons-gpl/PureDarwinRecovery/README.md), the last by `pdm4.py finish`.

Boot chain: m1n1, U-Boot, `EFI/BOOT/BOOTAA64.EFI` (xnu-loader with `nix/j713-loader*.patch`), `EFI/BOOT/kernel` with
`EFI/BOOT/boot-args.txt` and `ramdisk.img`.

## Build a release

You need [Nix](https://nixos.org/download/) and a lot of time and disk space the first time.

    nix build .#netboot-arm64-t8132 -o result-boot                      # loader, kernel and RAM disk

The boot stages are not built here. Use the ones from [gentoo-m4](https://github.com/vgs499p/gentoo-m4) v20261211.1, the
known good ones for this Mac: `boot/m1n1.bin` (`47c2964f...`) from the release and `esp/m1n1/boot.bin` (`c30c6f55...`)
from its zip. The first stage of Gravity Arch (`03117dab...`) hangs at its logo, and `pdm4.py` refuses it.
`pdm4.py release` puts PureDarwin's logo where theirs is and changes nothing else in them. The logo of an installed
PureDarwin only changes with a new install.

The root image comes from PureDarwin's released arm64 X13s image, which saves building LLVM and Mesa here:

    zstd -d puredarwin-arm64-x13s-VERSION.img.zst -o x13s.img
    python3 tools/j713/desktop_root.py x13s.img root.img

`desktop_root.py --update old.img new.img --tree RESULT` puts newly built packages into a copy of such a root.

Then put everything in one folder, which is what the app installs from:

    python3 tools/j713/pdm4.py release --version v1 \
        --loader result-boot/BOOTAA64.EFI --kernel result-boot/kernel --ramdisk result-boot/ramdisk.img \
        --root-image root.img --stage1 m1n1.bin --stage2 boot.bin \
        --boot-args "-v debug=0x21c keepsyms=1 gopconsole=1 serial_video_mirror=1 -nogzalloc_mode no_interrupt_masked_debug=1 @ROOT@ cpus=10 enable_sme=0 pdmtp=1 pdusb=1 pdssd=2 pdwifi=4 pdhaltlog=1 pdcpufreq=1" \
        out-j713/PureDarwin-v1

`@ROOT@` stays as it is: the installer puts the root partition there. The GPU driver is a
[GPL add-on](../../addons-gpl/PDAppleAGXStart/README.md) and is left out here. A kernel with it is for your own Mac only.

## Publish a release

The kernel must be the one without the add-on, `nix build .#kc.arm64.t8132-release.release`, and the root image must not
have Firefox in it (its name has rules of its own). Work through this list:

1. Commit everything the build was made from, and tag it with the version. The licences want exactly that source to be
   public. If it is not what the default branch has, tag a branch of its own.
2. Put [RELEASE.txt](RELEASE.txt), with the version filled in, into the root image as `/usr/share/licenses/FORK.txt`
   (`desktop_root.py --update ... --add`).
3. `nix build .#image-arm64-sc8280xp.sources` makes the archive of GPL and LGPL sources. Compare it with
   `/usr/share/licenses/SOURCE` in the root image, and publish it under the name that file gives.
4. `python3 tools/j713/pdm4.py pack out-j713/PureDarwin-v1 out-j713` makes the one file for GitHub. It refuses a kernel with
   the add-on. Look through what is in it for anything private.
5. Upload the file, the source archive and the installer app (`PureDarwin-Installer.zip`) to a release with that tag. Only
   then add what `pack` printed to the top of [releases.json](releases.json): that is what makes the app offer it. The address of the app in the front page has the version in it too.

## Try a change without reinstalling

    sudo tools/j713/pdm4.py update --kernel result-boot/kernel          # keeps a backup of what it replaces
    sudo tools/j713/pdm4.py update --boot-args "-v debug=0x218 rd=md0 cpus=1"
    sudo tools/j713/pdm4.py logs ~/pd-logs                              # after a start, in macOS

`logs` reads the boot partition directly, without mounting it, so it works when a start that hung left it dirty. It finds
the partition by `FORMAT.TXT` = `PDLOGS J713 v1`. `PDM4.JSN` next to it has the SHA-256 of every boot file, so a log can
be tied to the build that wrote it.

| File | From |
|---|---|
| `LOADER.TXT`, `STAGE.TXT` | xnu-loader, up to `Leaving UEFI boot services` |
| `KERNEL.TXT`, `PANIC.TXT`, `SYSTEM.TXT` | the kernel |
| `argon.log`, `neuswc.log`, `dmesg-boot.0.txt` | the desktop, from PureDarwin's own partition |

Before the kernel can draw text, progress shows as white blocks along the bottom of the screen (`pd_early_video_mark` in
`osfmk/arm/arm_init.c`). Photograph the screen.

## Input

m1n1 cannot read the internal keyboard. PureDarwin can, with `pdmtp=1` in the boot arguments; the
trackpad also needs Apple's firmware from this Mac (`tpfw.py`). Both work on hardware.

Installing makes PureDarwin the system that starts by default. Hold the power button to choose macOS, or make it the
default again in System Settings, General, Startup Disk.

## Keyboard lights, battery, clock and power

- Fn+F5 and Fn+F6 dim and brighten the keys, `sysctl machdep.keyboard_backlight` (0 to 100) and Settings do too.
  `pdkbdlight=N` sets the brightness at boot; more than 100 leaves it as the firmware had it.
- The battery is read from the SMC every 10 seconds; `pdbatt=0` leaves it out.
- The clock is macOS's, read from the power chip at boot and never written; `pdclock=0` leaves it out.
- Shut Down stops the SSD, tells the power chip to stay off and has the SMC cut the power; `pdpoweroff=0` leaves
  the Mac on at its last message instead.

`test_kbdlight.cpp`, `test_smc.cpp`, `test_pmu.cpp` and `test_ans.cpp` run these against models on the host.

## Licences

See [LICENSING.md](LICENSING.md).

## Desktop

The desktop is drawn on the CPU into the firmware's framebuffer, 1280x832 points at two pixels each way
(`SWC_SCALE=2` in `/etc/neuswc.env`). IOGOPFramebuffer converts it to the panel's 30-bit colour, and on this board uses the rows beside the camera housing that
m1n1 hides. `pdnotch=0` keeps the desktop below it. `test_gop.cpp` checks the conversion on the host.
Logs are in `/var/log/argon.log` and `/var/log/neuswc.log`.
