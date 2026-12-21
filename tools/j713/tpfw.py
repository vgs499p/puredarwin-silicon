#!/usr/bin/env python3
# Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
"""The J713 trackpad firmware, from this Mac's own copy of macOS.

    tpfw.py [--source J713_Multitouch.im4p] OUT/tpmtfw.bin

The trackpad controller has no firmware of its own; the host uploads it through the MTP.
Apple's file is not redistributable, so each Mac converts the one its macOS carries. The
output is the format asahi-installer's asahi_firmware/multitouch.py (MIT) produces for
Linux: a 32-byte "HIDF" header, then the firmware's property list as CBOR.

Python standard library only.
"""
import argparse
import glob
import pathlib
import plistlib
import struct
import sys
import xml.etree.ElementTree as ET

SOURCES = "/System/Volumes/Preboot/*/restore/Firmware/J713_Multitouch.im4p"


def der(data, at):
    """(tag, start, end) of the DER element at an offset."""
    tag, length, at = data[at], data[at + 1], at + 2
    if length & 0x80:
        n = length & 0x7F
        length, at = int.from_bytes(data[at:at + n], "big"), at + n
    if at + length > len(data):
        sys.exit("tpfw: truncated im4p")
    return tag, at, at + length


def im4p_payload(data):
    _, at, end = der(data, 0)
    parts = []
    while at < end:
        tag, start, at = der(data, at)
        parts.append((tag, data[start:at]))
    if len(parts) < 4 or parts[0][1] != b"IM4P" or parts[1][1] != b"mtfw" or parts[3][0] != 4:
        sys.exit("tpfw: not a multitouch im4p")
    if not parts[3][1].startswith(b"<"):
        sys.exit("tpfw: compressed im4p payloads are not supported")
    return parts[3][1].rstrip(b"\0")


def load_plist(xml):
    """Apple's serializer writes repeated values once, with ID and IDREF attributes."""
    seen = {}

    def expand(el):
        if "ID" in el.attrib:
            seen[el.attrib["ID"]] = el
        if "IDREF" in el.attrib:
            return expand(seen[el.attrib["IDREF"]])
        out = ET.Element(el.tag)
        out.text = el.text
        out.extend([expand(child) for child in el])
        return out

    plist = ET.Element("plist")
    plist.append(expand(ET.fromstring(xml.decode("ascii"))))
    return plistlib.loads(ET.tostring(plist))


class Interface:
    """Stands where the driver writes the interface number the MTP assigned."""


def encode(items):
    out, where = bytearray(), []

    def number(major, value):
        if value < 0x18:
            out.append(major | value)
        elif value <= 0xFF:
            out.extend((major | 0x18, value))
        elif value <= 0xFFFF:
            out.extend(struct.pack(">BH", major | 0x19, value))
        else:
            out.extend(struct.pack(">BI", major | 0x1A, value))

    def put(value):
        if isinstance(value, Interface):
            where.append(len(out))
            out.append(0)
        elif value is True:
            out.append(0xF5)
        elif value is False:
            sys.exit("tpfw: unexpected false in the property list")
        elif isinstance(value, dict):
            number(0xA0, len(value))
            for key, item in value.items():
                put(key)
                put(item)
        elif isinstance(value, list):
            number(0x80, len(value))
            for item in value:
                put(item)
        elif isinstance(value, str):
            text = value.encode() + b"\0"
            number(0x60, len(text))
            out.extend(text)
        elif isinstance(value, int):
            number(0x00, value)
        elif isinstance(value, bytes):
            # the data after the 3-byte header sits on a 4-byte boundary
            if len(value) > 0xFFFF:
                sys.exit("tpfw: firmware segment over 64 KiB")
            out.extend(b"\xd3" * (-(len(out) + 3) % 4))
            out.extend(struct.pack(">BH", 0x59, len(value)))
            out.extend(value)
        else:
            sys.exit("tpfw: unexpected %s in the property list" % type(value).__name__)

    put(items)
    if len(where) != 1:
        sys.exit("tpfw: expected one interface number, found %d" % len(where))
    return bytes(out), where[0]


def convert(im4p):
    plist = load_plist(im4p_payload(im4p))
    keys = [k for k in plist if k.startswith("C1FD")]
    if len(keys) != 1:
        sys.exit("tpfw: expected one trackpad entry, found %s" % keys)
    items = plist[keys[0]]
    for item in items:
        if item["Type"] == "Config":
            for interface in item["Config"]["Interface Config"]:
                if "HIDRecorder Descriptor" not in interface:
                    interface["bInterfaceNumber"] = Interface()
    blob, where = encode(items)
    return struct.pack("<4sIIII12x", b"HIDF", 1, 32, len(blob), where) + blob


def find_source():
    found = sorted(glob.glob(SOURCES))
    if not found:
        sys.exit("tpfw: no J713_Multitouch.im4p in this Mac's Preboot volume")
    return pathlib.Path(found[0])


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--source", type=pathlib.Path)
    p.add_argument("out", type=pathlib.Path)
    args = p.parse_args()
    source = args.source or find_source()
    data = convert(source.read_bytes())
    args.out.write_bytes(data)
    print("%s: %d bytes from %s" % (args.out, len(data), source))


if __name__ == "__main__":
    main()
