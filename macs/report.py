#!/usr/bin/env python3
# Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
"""What is inside this Mac, and how much of it the port already knows. Run it in macOS, without sudo:

    python3 macs/report.py              print the comparison
    python3 macs/report.py --save       also write macs/reports/BOARD.json, for a pull request

It reads the device tree macOS shows in the I/O registry and changes nothing. The registry also holds
serial numbers and keys, so only the fields named below are ever taken from it: what kind each part is
and where its registers are. Those are the same in every Mac of one model.

Python standard library only.
"""
import argparse
import json
import pathlib
import plistlib
import re
import struct
import subprocess
import sys

HERE = pathlib.Path(__file__).resolve().parent
KNOWN = "j713"

# what the port needs, the device tree nodes it is made of, and where the code is
PARTS = [
    ("Interrupts", ["aic"], "PDArmPlatformExpert/PDAppleAIC.cpp"),
    ("Watchdog and restart", ["wdt"], "PDArmPlatformExpert/PDAppleWatchdog.cpp"),
    ("Power switches of the chip", ["pmgr"], "every driver: its PMGR offsets"),
    ("Battery, lights, power off", ["smc", "nub-spmi0"], "PDAppleMTP/PDAppleSMC.h, PDApplePMU.h"),
    ("Keyboard and trackpad", ["mtp", "dart-mtp", "dockchannel-mtp"], "PDAppleMTP/PDAppleMTP.cpp"),
    ("Keyboard backlight", ["fpwm1"], "PDAppleMTP/PDKeyboardLight.h"),
    ("SSD", ["ans", "sart-ans"], "PDAppleNVMe/PDAppleANS.h"),
    ("USB", ["usb-drd0", "dart-usb0", "atc-phy0", "usb-drd1", "dart-usb1", "atc-phy1", "nub-spmi-a0"],
     "PDAppleUSB/PDAppleUSB.cpp"),
    ("Wi-Fi's bus", ["apcie", "dart-apcie0", "gpio0"], "PDApplePCIe/PDAPCIePort.h"),
    ("GPU", ["sgx"], "PDAppleAGX, addons-gpl/PDAppleAGXStart"),
]
NAME = re.compile(r"[A-Za-z0-9,._-]{1,40}")


def strings(value):
    """The strings of a device tree property, as far as they look like names."""
    if not isinstance(value, bytes):
        return []
    return [s for s in value.decode("ascii", "replace").split("\0") if NAME.fullmatch(s)]


def text(value):
    if not isinstance(value, bytes):
        return ""
    return re.sub(r"[^ -~]", "", value.split(b"\0")[0].decode("ascii", "replace"))[:80]


def cells(value):
    return struct.unpack(f"<{len(value) // 8}Q", value[:len(value) // 8 * 8]) if isinstance(value, bytes) else ()


def children(node):
    return node.get("IORegistryEntryChildren", [])


def find(node, name):
    if node.get("IORegistryEntryName") == name:
        return node
    for child in children(node):
        found = find(child, name)
        if found is not None:
            return found
    return None


def wifi_chip(node):
    """The kind of the node that is the Wi-Fi chip itself; another node has the same name."""
    kinds = strings(node.get("compatible"))
    if kinds and kinds[0].startswith("wlan-pcie"):
        return kinds
    return next(filter(None, map(wifi_chip, children(node))), [])


def translate(address, ranges):
    """A device's address as the CPU sees it: arm-io's ranges are (device, CPU, size)."""
    for device, cpu, size in zip(ranges[0::3], ranges[1::3], ranges[2::3]):
        if device <= address < device + size:
            return address - device + cpu
    return address


def describe(registry):
    root, io = find(registry, "device-tree"), find(registry, "arm-io")
    if root is None or io is None:
        sys.exit("report: no device tree here; run this in macOS on a Mac with Apple silicon")
    ranges = cells(io.get("ranges"))
    board = (strings(root.get("target-sub-type")) or [""])[0]
    product = find(registry, "product") or {}
    nodes = {}
    for node in children(io):
        name, kinds, regs = node.get("IORegistryEntryName", ""), strings(node.get("compatible")), cells(node.get("reg"))
        if NAME.fullmatch(name) and kinds:
            nodes[name] = {"kind": kinds, "registers": [
                [hex(translate(a, ranges)), hex(size)] for a, size in zip(regs[0::2], regs[1::2]) if size]}
    return {
        "board": re.sub(r"ap$", "", board.lower()), "model": text(root.get("model")),
        "name": text(product.get("product-name")),
        "chip": (strings(io.get("compatible")) or [""])[-1].split(",")[-1],
        "chip_name": text(product.get("product-soc-name")),
        "cores": sum(bool(re.fullmatch(r"cpu\d+", c.get("IORegistryEntryName", "")))
                     for c in children(find(registry, "cpus") or {})),
        "camera_housing": bool(sum(product.get("partially-occluded-display") or b"")),
        "wifi": wifi_chip(registry), "nodes": dict(sorted(nodes.items())),
    }


def compare(mac, known):
    """[(part, verdict, details, code)], where a verdict is same, moved, different or missing."""
    rows = []
    for part, names, code in PARTS:
        verdict, details = "same", []
        for name in names:
            here, there = mac["nodes"].get(name), known["nodes"][name]
            if here is None:
                found, why = "missing", f"no {name}"
            elif here["kind"][0] != there["kind"][0]:
                found, why = "different", f"{name} is {here['kind'][0]}, not {there['kind'][0]}"
            elif here["registers"] != there["registers"]:
                found, why = "moved", f"{name} at " + (here["registers"] or [["no address"]])[0][0]
            else:
                continue
            details.append(why)
            verdict = max(verdict, found, key=["same", "moved", "different", "missing"].index)
        rows.append((part, verdict, ", ".join(details), code))
    same = mac["wifi"][:1] == known["wifi"][:1]
    rows.append(("Wi-Fi chip", "same" if same else "different" if mac["wifi"] else "missing",
                 "" if same else " ".join(mac["wifi"][:1]), "PDApplePCIe/PDBCMChip.h"))
    return rows


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--save", action="store_true", help="write macs/reports/BOARD.json")
    args = parser.parse_args()
    try:
        command = ["/usr/sbin/ioreg", "-a", "-l", "-p", "IODeviceTree"]
        out = subprocess.run(command, capture_output=True, check=True).stdout
    except (OSError, subprocess.CalledProcessError):
        sys.exit("report: run this in macOS")
    mac = describe(plistlib.loads(out))
    if not re.fullmatch(r"[a-z]+\d+[a-z]*", mac["board"]):
        sys.exit("report: this Mac's board name is not one I understand")
    print(f"{mac['name']}\nmodel {mac['model']}, "
          f"board {mac['board']}, chip {mac['chip']} ({mac['chip_name']}), {mac['cores']} cores\n")
    saved = HERE / "reports" / (KNOWN + ".json")
    if saved.is_file():
        rows = compare(mac, json.loads(saved.read_text()))
        print(f"Compared with the Mac that works ({KNOWN}):\n")
        for part, verdict, details, code in rows:
            print(f"  {verdict:10} {part}{': ' + details if details else ''}")
            if verdict != "same":
                print(f"{'':13}see {code}")
        print("\nsame: same kind, same address. moved: same kind, other address, often a small change."
              "\ndifferent, missing: needs work. 'same' does not mean it works: wiring can still differ.")
    if args.save:
        target = HERE / "reports" / (mac["board"] + ".json")
        nodes = ",\n".join(f"  {json.dumps(k)}: {json.dumps(v)}" for k, v in mac.pop("nodes").items())
        target.write_text(json.dumps(mac, indent=1)[:-2] + ',\n "nodes": {\n' + nodes + "\n }\n}\n")
        print(f"\nSaved {target.relative_to(HERE.parent)}. Read it before you share it.")
    else:
        print("\nAdd --save to write it to a file for a pull request.")


if __name__ == "__main__":
    main()
