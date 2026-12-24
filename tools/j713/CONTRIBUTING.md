# Contributing to the Mac port

PureDarwin's [CONTRIBUTING.md](../../CONTRIBUTING.md) applies here in full. This page adds what is
different about a port that runs on newer Apple silicon Macs and shares the disk with macOS. So far that is one
Mac, the 13-inch MacBook Air with M4, whose board is called J713.

## Where to send a change

| Change | Send it to |
|---|---|
| Anything not about Macs | [PureDarwin](https://github.com/PureDarwin/PureDarwin), not this fork |
| Mac drivers, loader patches, `macs`, `tools/j713`, `addons-gpl` | this fork, against its default branch |

The port's drivers were written after reading GPL sources (see [LICENSING.md](LICENSING.md)). Do not
offer them to PureDarwin as clean-room work. Raise them there first and say how they were written.

Good first changes: the installer app, documentation, the tests in `tools/j713`, and reports from
your own Mac. For a kernel driver, the loader or anything that writes to a disk, open an issue first.

## Sources and licences

* New files are `MPL-2.0 OR BSD-2-Clause`, with the copyright and SPDX lines at the top.
* Code from Gravity Linux's kernel or installer, or any other GPL-only code, goes only in `addons-gpl/`. The rest
  of the tree has to build and start without it. Nothing outside `addons-gpl/` may copy from it.
* Hardware facts may come from Linux, m1n1 or Gravity Linux: register addresses, bit meanings, message
  layouts, the order of operations. Write the code yourself, and add what you read to the table in
  LICENSING.md in the same pull request.
* No code or knowledge from decompiled Apple software, and no leaked material. Watching how your own
  Mac's hardware behaves is fine.
* Say which parts a model helped write, with an `Assisted-by:` line in the commit. PureDarwin's rules
  on AI-assisted work apply: you have read every line and can explain it.

## What never goes in the repository, an issue or a release

* Apple's or Broadcom's firmware (`tpmtfw.bin`, `wififw.bin`, `*.im4p`), not even in part. The tools
  take it from each Mac's own macOS.
* m1n1, U-Boot, device trees, kernels, RAM disks and disk images. Link to where they come from. The one
  exception is a release made with the [release checklist](README.md#publish-a-release): its kernel has nothing from
  `addons-gpl/`, and its licences and the source of everything in it are published or linked with it.
* A kernel that includes `addons-gpl/`. It is for your own Mac until its licensing is settled.
* Wi-Fi addresses, serial numbers, network names, passwords, and logs or photos that show them.

## Anything that writes to a disk

A mistake here costs somebody their Mac's contents, so these are not negotiable:

* All disk writing on the macOS side is in `pdm4.py` and in `addons-gpl/PureDarwinRecovery`. The app only runs them.
* Find a partition by what is on it (the marker, volume ID, label and neighbours), never by a number
  such as `disk0s5`. If it is not certain, change nothing.
* Check everything that can fail before the first write: files, sizes, free space, firmware.
* Never change a partition PureDarwin did not make. Only PureDarwin Recovery shrinks macOS, with Gravity Installer's code
  and checks. Do not change how it treats the disk.
* Never clean up a folder that is or was a mount point with a recursive delete. Use `rmdir`. A cleanup
  like that once erased a whole boot partition.
* Read back what was written, from the disk itself.
* In the kernel, a new driver that writes starts switched off behind its own boot argument.
* Test on disk images. A pull request that was only tried on a real disk is not finished.
* Use only the boot stages listed in `pdm4.py`. A new one is added after it has started this Mac.

## Tests

Run the ones for the part you changed. None of them needs root, and none touches a real disk.

| Part | Command |
|---|---|
| Installing, updating | `python3 tools/j713/test_pdm4_root.py`, `python3 tools/j713/test_pdm4_release.py`, `python3 tools/j713/test_pdm4_update.py BOOT_BIN` |
| The installer app | `tools/j713/installer/test.sh` |
| The status page | `python3 macs/status.py --check` |
| GPU add-on | `sh addons-gpl/PDAppleAGXStart/test.sh` |
| A driver | its `tools/j713/test_*.cpp`; the command is at the top of the file |
| Shared kernel code | also build and start x86_64, as PureDarwin asks |

## Say how far it was tested

Use these words, in pull requests, commits and documentation:

* **works on hardware**: seen on a real MacBook Air M4. Add the kernel's version, the boot arguments,
  and a photo or log.
* **tested against a model**: passes on a computer, never started on the Mac.
* **written**: compiles, and nothing more.

Do not round up. "Should work" is "written".

## Keep the status page true

When something starts or stops working on a Mac, change `macs/BOARD.json` in the same pull request, with the version and
the day, and run `python3 macs/status.py`. A Mac that is not in the list starts with
[Add your Mac](../../docs/ADD-A-MAC.md).

## Reporting a problem

Use the "MacBook Air M4" form. In the installer app, **Save Logs** collects what the last start wrote.
Look through the files before you attach them.
