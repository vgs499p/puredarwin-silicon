# PureDarwin on the 13-inch MacBook Air M4 (J713, T8132)

Experimental. XNU starts but does not reach userspace yet; it boots from a RAM disk because
there is no Apple storage driver.

## Layout

Installed with [Gravity Installer](https://gravitylinux.org) in its UEFI mode, the same shape
as a 6 GB Gravity Linux install:

| Partition | Size | Contents |
|---|---|---|
| startup stub (APFS) | 2.5 GB | m1n1 first stage, macOS firmware; made by Gravity Installer |
| EFI System Partition | 1 GiB | m1n1 second stage (m1n1, U-Boot, DTB), xnu-loader, kernel collection, RAM disk, log files |
| free | rest of what you choose | for the PureDarwin root, once XNU can reach the NVMe |

Gravity's Linux mode would create the root partition too, but it requires 30 GB.

Boot chain: m1n1 → U-Boot → `EFI/BOOT/BOOTAA64.EFI` (xnu-loader with `nix/j713-loader.patch`)
→ `EFI/BOOT/kernel` with `EFI/BOOT/boot-args.txt` and `ramdisk.img`.

## Use

    # build the kernel collection (slow; 100+ derivations the first time)
    nix build .#kc-arm64-t8132-debug -o result-kc

    # package: a payload dir holds BOOTAA64.EFI, kernel, ramdisk.img, boot-args.txt;
    # single files override it
    tools/j713/pdm4.py package --payload PAYLOAD --kernel result-kc/<kernel collection> \
        --stage2 <m1n1/boot.bin> --stage1 <m1n1.bin> OUT

Use the boot stages from [gentoo-m4](https://github.com/vgs499p/gentoo-m4) v20261211.1, the
known-good J713 configuration: stage one is the release's `boot/m1n1.bin` (`47c2964f…`), stage
two the `esp/m1n1/boot.bin` in its zip (`c30c6f55…`). Gravity Arch's stage one (`03117dab…`)
hangs at the white Arch logo; `package` refuses it.

The first package (December 2026) used GPT's last test files: the 30-bit-GOP loader
(`4f419bb4…`), the FIQ-diagnostic kernel (`1a40b5c5…`, built from this tree's first
`j713:` commit), its 32 MiB echo-only diagnostic RAM disk, and Gravity Arch's first stage, which hung at
its logo. It was replaced by the EL2-trap-fix package with gentoo-m4's stages.

    # install (opens Gravity Installer; pick PureDarwin M4 and about 6 GB)
    tools/j713/pdm4.py install OUT

    # after a boot attempt, in macOS
    sudo tools/j713/pdm4.py logs ~/pd-logs

    # try a new kernel or boot arguments without reinstalling (keeps a backup)
    sudo tools/j713/pdm4.py update --kernel result-j713/kernel
    sudo tools/j713/pdm4.py update --boot-args "-v debug=0x218 rd=md0 cpus=1"

Any single file can replace the payload's: `--loader`, `--kernel`, `--ramdisk`, `--boot-args`.

`logs` reads the ESP's FAT32 directly, without mounting, so it works when a hung boot left the
volume dirty and macOS refuses to mount it. It finds the ESP by `FORMAT.TXT` = `PDLOGS J713 v1`,
the same marker xnu-loader uses to pick where to write `LOADER.TXT`. `PDM4.JSN` on the ESP
records the SHA-256 of every boot file, so a log can be tied to the build that wrote it.

## Logs and markers

- `LOADER.TXT` (64 KiB): everything xnu-loader did, up to `Leaving UEFI boot services`.
- `KERNEL.TXT`, `PANIC.TXT`, `SYSTEM.TXT`, `STAGE.TXT`: reserved for XNU and userspace once
  XNU can write to the disk; empty for now.
- After the handoff, progress shows as white 64×64 blocks along the bottom of the panel
  (see `pd_early_video_mark` in `osfmk/arm/arm_init.c`). Photograph the screen.

## Input

m1n1 cannot read the internal keyboard. PureDarwin can, with `pdmtp=1` in the boot arguments; the
trackpad also needs Apple's firmware from this Mac (`tpfw.py`) and has not worked on hardware yet.
Choose PureDarwin from Startup Options (hold the power
button), and use macOS's `bless`/Startup Disk to return.

## Licences

See [LICENSING.md](LICENSING.md).
