# What works on which Mac

<!-- Written by macs/status.py from macs/*.json. Change those files, not this one. -->

Only what somebody saw on the Mac itself counts as working. A driver that compiles, or passes its tests on a
computer, does not. To change a line or add your Mac, see [Add your Mac](ADD-A-MAC.md).

| | Meaning |
|---|---|
| :white_check_mark: | Works |
| :warning: | Partly |
| :x: | Not yet |
| :grey_question: | Nobody has tried |
| :heavy_minus_sign: | This Mac does not have it |

<a id="j713"></a>

## MacBook Air, 13-inch, M4 (2025)

Mac16,12, board J713, chip M4 (T8132). Last tried: v36, 2026-12-24.
Tested by [vgs499p](https://github.com/vgs499p).

### Starting

| | Feature | First seen working | Notes |
|---|---|---|---|
| :white_check_mark: | Starting from the SSD to the desktop | 2026-12-21, v13 |  |
| :white_check_mark: | All CPU cores | 2026-12-21, v21 | All 10. Idle cores do not save power yet. |
| :white_check_mark: | Restart | 2026-12-22, v24 |  |
| :white_check_mark: | Shut Down | 2026-12-23, v30 |  |
| :x: | Sleep |  |  |
| :white_check_mark: | Clock | 2026-12-23, v32 | Taken from macOS's clock and never written back. |

### Built in

| | Feature | First seen working | Notes |
|---|---|---|---|
| :white_check_mark: | Keyboard | 2026-12-21, v6 | Not in the boot menus before PureDarwin starts. |
| :white_check_mark: | Trackpad or mouse | 2026-12-21, v9 |  |
| :white_check_mark: | SSD | 2026-12-21, v13 | Writes only to PureDarwin's own partition. |
| :white_check_mark: | Battery level | 2026-12-23, v29w |  |
| :white_check_mark: | Caps Lock light and keyboard backlight | 2026-12-23, v29w |  |
| :x: | Touch ID |  |  |
| :x: | Camera |  |  |
| :x: | Speakers, microphone, headphones |  |  |

### Screen and graphics

| | Feature | First seen working | Notes |
|---|---|---|---|
| :white_check_mark: | Built-in screen at full resolution | 2026-12-23, v32 | Retina, up to the edges of the camera housing. |
| :x: | Screen brightness |  |  |
| :x: | External screens |  |  |
| :warning: | GPU |  | Draws test pictures right. The desktop on it is much slower than on the CPU, tears and has glitches, so it is off. |
| :warning: | Desktop speed |  | Drawn by the CPU. v35 was usable, v36 got slower; the reason is not found yet. |

### Connections

| | Feature | First seen working | Notes |
|---|---|---|---|
| :white_check_mark: | Wi-Fi | 2026-12-23, v28 | Not on networks that only allow WPA3. |
| :x: | Bluetooth |  |  |
| :white_check_mark: | USB 2 devices and charging a phone | 2026-12-21, v10 | Both ports; a hub and a keyboard. |
| :x: | USB 3 and Thunderbolt speeds |  |  |
| :heavy_minus_sign: | Ethernet |  | USB adapters do not work. |

### Software

| | Feature | First seen working | Notes |
|---|---|---|---|
| :white_check_mark: | Firefox | 2026-12-23, v28 | Loads pages; its old-style dialogs draw wrong. |
| :grey_question: | Installer app for macOS |  | Tested without a real disk. It has not installed a Mac yet. |
| :warning: | Updates that keep your files |  | A new kernel keeps them. A new desktop erases PureDarwin's partition. |
