# Add your Mac

You need a Mac with Apple silicon, a backup, and patience for restarts. You do not need to finish: a pull request
that gets one step further is welcome, and so is one that only says what is inside your Mac.

Read [the port's rules](../tools/j713/CONTRIBUTING.md) first. The ones that matter most here: no code or knowledge
from decompiled Apple software, no firmware in the repository, and great care with anything that writes to a disk.

## How far away is your Mac?

| Your Mac | Work |
|---|---|
| Other Macs with the plain M4: 15-inch MacBook Air, 14-inch MacBook Pro, iMac, Mac mini | The least. Same chip, so mostly the same addresses. The parts around the chip differ. |
| M4 Pro, M4 Max, and older or newer chips | A new kernel configuration, other addresses, often other versions of each part, and other GPU settings. |

This is an estimate. Nobody has started PureDarwin on any of them.

## Step 1: say what is inside

In macOS, without `sudo`:

    python3 macs/report.py --save

It compares your Mac with the one that works, part by part, and writes `macs/reports/BOARD.json`. It takes only the
kind and the addresses of each part, which are the same in every Mac of one model. Look through the file anyway.

Then make the status file and the pages:

    python3 macs/status.py --new BOARD
    python3 macs/status.py

Everything in `macs/BOARD.json` starts as `untested`. Set what your Mac does not have to `none`, such as the battery
of a Mac mini, add your GitHub name to `testers`, and run `status.py` again.

**That is a complete pull request.** Send it before you write code, so that others know somebody is on it.
If you do not use git, paste the file into [an issue](https://github.com/vgs499p/puredarwin-silicon/issues/new?template=new-mac.yml).

## Step 2: get the boot stages working

PureDarwin starts through the same first stages as Linux: m1n1 and U-Boot. If Linux does not start
that way on your Mac, begin there, with [Gravity Linux](https://gravitylinux.org) or
[Asahi Linux](https://asahilinux.org). Note the exact versions that work. Bad boot stages look the same as a bad kernel.

## Step 3: teach the code about your Mac

Every driver looks for the name `J713AP`, so on any other Mac all of them stay off. That is on purpose. Add your Mac
to one at a time.

| Part | Where | What to look at |
|---|---|---|
| Boot loader | `nix/j713-loader*.patch` | It accepts only `apple,j713` with `apple,t8132`, and gives the kernel the model name, the interrupt controller and the list of cores |
| Kernel | `src/Kernel/xnu/config/MASTER.arm64.t8132`, `board_config.h`, `nix/boards.nix` | Only for another chip: its own configuration beside the M4's |
| Interrupts | `PDArmPlatformExpert/PDAppleAIC.cpp` | The size and layout it checks for |
| Watchdog, restart | `PDArmPlatformExpert/PDAppleWatchdog.cpp` | Do this early: without it the Mac restarts by itself after a short while |
| CPU speed | `PDArmPlatformExpert/PDAppleCPUSpeed.cpp` | The clusters and their fast levels |
| Screen | `IOGOPFramebuffer` | Which rows are beside the camera housing |
| Keyboard, trackpad | `PDAppleMTP`, `tools/j713/tpfw.py` | Laptops only; the trackpad firmware has the board's name |
| Battery, lights, power off | `PDAppleMTP/PDAppleSMC.h`, `PDApplePMU.h`, `PDAppleSMCBattery` | Addresses, and the SMC's names for things |
| SSD | `PDAppleNVMe` | Addresses. Read the rule about writing below |
| USB | `PDAppleUSB` | The number of ports and the bus of the port controllers |
| Wi-Fi | `PDApplePCIe` | Which pin switches the chip on, which PCIe port it is on, and which chip it is |
| GPU | `PDAppleAGX`, `addons-gpl/PDAppleAGXStart` | Last. Its settings are made for one chip |
| Installer | `MODEL`, `BOARD`, `FIRMWARE` and `GOOD_STAGES` in `tools/j713/pdm4.py` | The very last: it is what lets other people install |

The names of folders are below `src/Kernel/Extensions` unless they start with something else.

Good sources are the Linux device tree of your Mac, m1n1, and your own report. `same` in the report means same kind
and same address. It cannot see how pins are wired, so check those in the device tree.

Prefer a small table with one row for each Mac over a second copy of a driver. If you need the same `J713AP` check in
a third place, move it into one function first, in its own pull request.

## Step 4: switch things on in this order

One new thing for each start. Each driver is off unless its boot argument is there, so a bad one cannot hide the rest.

| Order | Boot argument | You are done when |
|---|---|---|
| 1 | `cpus=1` | White squares appear along the bottom of the screen, then text, then a shell from the RAM disk |
| 2 | | It stays up for ten minutes: the watchdog is right |
| 3 | `pdmtp=1` | You can type |
| 4 | `pdusb=1` | A USB keyboard types |
| 5 | `pdssd=1` | It reads the SSD. The first 64 MiB of a partition have the same checksum in macOS |
| 6 | `pdssd=2` | It starts from its own partition. Only after 5, and only this partition is ever written |
| 7 | `cpus=2`, then `4`, then all | The desktop stays up with every core busy |
| 8 | `pdwifi=1`, `2`, `3`, `4` | Chip found, firmware running, firmware answers, network works |
| 9 | `pdcpufreq=2`, then `1` | It lists the speeds, then uses them |
| 10 | `pdgpu=1` to `5` | Each level does one thing more; `PDAppleAGX.cpp` lists them |

`sudo tools/j713/pdm4.py update` changes the kernel or the boot arguments without installing again, and `logs` copies
what the last start wrote. When nothing is written, film the screen: the last line is what you need.

## Step 5: the pull request

Make one for each part, against this repository's default branch: your report first, then the loader, then one driver
at a time. In each one:

- [ ] Say what you saw on your Mac, with the boot arguments and a photo or log. Remove serial numbers, network names
      and addresses first.
- [ ] Say that the MacBook Air still works, or that you could not test it. Somebody who has one will.
- [ ] Update `macs/BOARD.json` with the day and the version you saw it work, and run `python3 macs/status.py`.
- [ ] Run the tests for the part, listed in [the rules](../tools/j713/CONTRIBUTING.md#tests).
- [ ] Add what you read to [LICENSING.md](../tools/j713/LICENSING.md).

Use the states as they are meant: `works` is something you saw on the Mac. `partly` needs a note that says what is
wrong. Do not round up.

## Stuck?

Open a draft pull request or an issue early, with what you have. A photo of a panic is a good question.
