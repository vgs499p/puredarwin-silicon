# Licensing of the Mac port

This branch is PureDarwin (https://github.com/PureDarwin/PureDarwin) at commit
`cc8e0b46619f260f768e9b7858fa0c55c2e9ab67` plus support for the 13-inch MacBook Air M4
(J713, T8132). Everything up to that commit is PureDarwin's work or comes from the projects
named in [NOTICE](../../NOTICE), and keeps its own licence. The licence of any file is the one
stated in that file; this page only explains where the new ones came from.

The port was written with AI assistance.

## New files

"PD" is `MPL-2.0 OR BSD-2-Clause`, PureDarwin's licence for new code.

| Files | Licence | Consulted |
|---|---|---|
| `PDAppleMTP/PDAppleMTP.cpp` | PD, and MIT for adapted parts | Linux `dockchannel-hid.c` (GPL-2.0 OR MIT; parts adapted under MIT), `rtkit.c`, `rtkit-helper.c`, `mailbox.c`, `dockchannel.c`, `apple-dart.c` (GPL-2.0-only), `hid-magicmouse.c` (GPL-2.0-or-later; trackpad frame layout) |
| `PDAppleMTP/PDAppleSMC.*` | PD | Linux `macsmc.c`, `gpio-macsmc.c`, `rtkit.c` (GPL-2.0-only OR MIT) |
| `PDAppleMTP/PDAppleMTPHID.*` | PD | |
| `PDAppleNVMe/*` | PD | Linux `nvme/host/apple.c` (GPL-2.0), `rtkit.c`, `sart.c` (GPL-2.0-only OR MIT), `pmgr-pwrstate.c`; m1n1 `nvme.c` |
| `PDAppleUSB/*` | PD | Linux `dwc3-apple.c` (GPL-2.0), `apple-dart.c` (GPL-2.0-only); m1n1 `spmi.c`, `tps6598x.c`; for `PDTypeC.*` also `spmi-apple-controller.c`, `tipd/core.c`, `tipd/spmi.c` (GPL-2.0) |
| `PDAppleAGX/*` | PD | Gravity Linux `drivers/gpu/drm/gravity` (GPL-2.0-only) for the hardware and firmware facts, m1n1's GPU handoff |
| `PDApplePCIe/*` | PD | Linux `pcie-apple.c` (GPL-2.0), `io-pgtable-dart.c` (GPL-2.0-only), `pinctrl-apple-gpio.c`, `brcmfmac` (ISC); m1n1 `pcie.c`, `dart.c` (GPL-2.0-or-later) |
| `PDAppleSMCBattery/*` | PD | Linux `macsmc-power.c`, `macsmc-reboot.c` (GPL-2.0-only OR MIT) |
| `PDAppleMTP/PDApplePMU*` | PD | Linux `spmi-apple-controller.c` (GPL-2.0); the clock and the power flag from this Mac's own device tree |
| `PDAppleMTP/PDKeyboardLight.h` | PD | Linux `pwm-apple.c` (GPL-2.0 OR MIT) |
| `PDDRMasahi/*` | PD; MIT for the headers in `include/uapi/drm` | Mesa's and Gravity Linux's `asahi_drm.h` (MIT) |
| `PDArmPlatformExpert/PDAppleCPUSpeed.*` | PD | m1n1 `cpufreq.c` (GPL-2.0-or-later), Gravity Linux's `t8132.dtsi` (GPL-2.0+ OR MIT) |
| `IOGOPFramebuffer` (changes) | PD | |
| `PDArmPlatformExpert/PDAppleWatchdog.*` | PD | Linux `apple_wdt.c` (GPL-2.0-only OR MIT) |
| `PDArmPlatformExpert/PDAppleAIC.cpp`, `PDArmCPU.cpp` (changes) | PD | Linux `irq-apple-aic.c` (GPL-2.0-or-later), AsahiLinux/docs `hw/cpu/smp.md` (CC-BY-3.0), m1n1 `smp.c` |
| `src/Kernel/xnu`, `CommonCrypto`, `libSystem` (changes) | APSL-2.0, as the files changed; each says so below its licence, with the dates, as the APSL asks | |
| `nix/j713-loader*.patch` | BSD-3-Clause, as xnu-loader | |
| `macs/*`, `docs/STATUS.md`, `docs/ADD-A-MAC.md` | PD | |
| `tools/j713/*` | PD | asahi-installer `multitouch.py` (MIT; the output format of `tpfw.py`) |

Everything in `addons-gpl/` is GPL-2.0-only:

| Folder | From |
|---|---|
| `PDAppleAGXStart` | Gravity Linux's GPU driver |
| `PureDarwinRecovery` | Instructions to build a changed Gravity Installer 0.1.8, commit `df38c454`. The installer app starts it as a separate program and talks to it over a pipe. The built app has its licence and complete changed source inside. Gravity's name and logo are not used as PureDarwin's; the original is credited in its window |

## What has and has not been established

- The GPL-only sources above were read for hardware facts: register addresses, bit meanings,
  message layouts and the order of operations. No code from them was knowingly copied.
- The new files were compared by machine with the Linux files above, the m1n1 sources and the
  whole Gravity GPU driver, looking for runs of ten identical tokens. The only file with
  meaningful overlap was `PDAppleMTP.cpp` with `dockchannel-hid.c`, which now carries that
  file's MIT notice.
- That comparison finds copied text, not every form of derivation. Because the GPL-only sources
  were read before writing, this is **not clean-room work**, and it is not legal advice.
  PureDarwin's [CONTRIBUTING.md](../../CONTRIBUTING.md) asks for this to be said before any of
  it is offered upstream. `PDAppleAGX`, `PDAppleNVMe`, `PDApplePCIe`, `PDAppleUSB` and the DART code in
  `PDAppleMTP` are the parts to raise.
- Code from Gravity's GPU driver is GPL-2.0-only. It lives in its own component,
  [addons-gpl/PDAppleAGXStart](../../addons-gpl/PDAppleAGXStart/README.md), and must not be put into these files.

## Not in this repository

These are needed to run the port but are not ours to redistribute, and `.gitignore` keeps them
out:

- Apple's trackpad firmware (`tpmtfw.bin`, `*.im4p`). `tpfw.py` converts the copy in each Mac's
  own macOS.
- Apple's and Broadcom's Wi-Fi firmware (`wififw.bin`). `wififw.py` packs the copy in each Mac's
  own macOS; the file also holds that Mac's Wi-Fi address.
- Gravity Linux's logo, which the m1n1 in gentoo-m4's boot stages shows at startup. `pdm4.py release` replaces it with
  PureDarwin's (`bootlogo.py`) and checks that every other byte is the known good one.
- m1n1, U-Boot and the device tree as files in git (`m1n1.bin`, `boot.bin`, `*.dtb`): GPL-2.0-or-later, MIT and
  BSD. Get them, with their source, from their own projects.
- Built kernels, RAM disks and loaders.

## Published releases

A build combines code under several licences (NOTICE, section 2). A release therefore has:

- a kernel with nothing from `addons-gpl/` or drm-kmod in it. Its parts are under the APSL-2.0, MPL-2.0, BSD and MIT
  licences. GPL-2.0-only code cannot be put in one program with APSL-2.0 code and given to others;
- a root image made from PureDarwin's own release, whose GPL and LGPL programs are separate programs. Their source goes
  out with every release, and the image's `/usr/share/licenses` says what is under which licence;
- the boot stages, separate programs too, with a link to their source;
- a tag on the exact source of everything else;
- [RELEASE.txt](RELEASE.txt), which says all this to whoever has only the files.

This is how the licences were read here. It is not legal advice.
