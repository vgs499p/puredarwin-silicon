#!/usr/bin/env python3
# Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
"""The Wi-Fi firmware, from this Mac's own copy of macOS.

    wififw.py OUT/wififw.bin

Apple's files are not redistributable, so each Mac packs the ones its macOS loads: the driver names
them in the I/O registry. The output also holds this Mac's Wi-Fi address: keep it to yourself.

Format, little-endian: "PDWF", version 1, entry count, total size; then for each entry a 4-character
tag, offset, length and CRC-32; then the data, each at a multiple of 16. The settings (NVRAM) text
becomes the form the chip takes, as Linux's brcmfmac/firmware.c (ISC) makes it.

Python standard library only.
"""
import pathlib
import plistlib
import re
import struct
import subprocess
import sys
import zlib

ROOT = pathlib.Path("/usr/share/firmware/wifi")
TAGS = {"Firmware": b"FW  ", "Signature": b"SIG ", "NVRAM": b"NVRM", "Regulatory": b"CLM ", "TxCap": b"TXCP"}


def registry(*args):
    out = subprocess.run(["/usr/sbin/ioreg", "-a", "-r", "-l", *args], capture_output=True, check=True).stdout
    return plistlib.loads(out) if out else []


def find(nodes, key):
    for node in nodes:
        if key in node:
            return node[key]
        value = find(node.get("IORegistryEntryChildren", []), key)
        if value is not None:
            return value
    return None


def nvram(text, mac=None):
    """key=value lines to NUL-terminated strings, zero padding and a length check word."""
    out, boardrev = bytearray(), False
    for line in re.split(rb"[\r\n\0]+", text):
        line = re.match(rb"[\x20-\x7e]*", line.lstrip(b" \t")).group()
        key, eq, value = line.partition(b"=")
        if not eq or not key or b"#" in key or b" " in key or key == b"RAW1":
            continue
        if key.startswith((b"devpath", b"pcie/")):
            sys.exit("wififw: settings for several devices in one file are not supported")
        if key == b"macaddr" and mac:
            continue
        boardrev = boardrev or key.startswith(b"boardrev")
        out += key + b"=" + value.split(b"#")[0] + b"\0"
    if not boardrev:
        out += b"boardrev=0xff\0"
    if mac:
        out += b"macaddr=" + mac.hex(":").encode() + b"\0"
    out += bytes(4 - len(out) % 4)
    words = len(out) // 4
    return bytes(out) + struct.pack("<I", ((~words & 0xFFFF) << 16) | (words & 0xFFFF))


def pack(entries):
    at = (16 + 16 * len(entries) + 15) & ~15
    table, data = b"", b""
    for tag, blob in entries:
        table += struct.pack("<4sIII", tag, at + len(data), len(blob), zlib.crc32(blob))
        data += blob + bytes(-len(blob) % 16)
    return struct.pack("<4sIII", b"PDWF", 1, len(entries), at + len(data)) + table + data


def convert():
    nodes = registry("-c", "AppleBCMWLANCore")
    files, chip = find(nodes, "RequestedFiles"), find(nodes, "ChipSet")
    if not files or chip != 4388:
        sys.exit("wififw: macOS has not loaded firmware on a BCM4388 here; is Wi-Fi on?")
    mac = find(registry("-p", "IODeviceTree", "-n", "wlan"), "local-mac-address")
    entries = []
    for kind, tag in TAGS.items():
        path = (ROOT / files[0][kind]).resolve()
        if ROOT not in path.parents:
            sys.exit(f"wififw: unexpected path {path}")
        data = path.read_bytes()
        print(f"{kind}: {path.relative_to(ROOT)}, {len(data)} bytes")
        entries.append((tag, nvram(data, mac) if kind == "NVRAM" else data))
    return pack(entries)


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    pathlib.Path(sys.argv[1]).write_bytes(convert())
