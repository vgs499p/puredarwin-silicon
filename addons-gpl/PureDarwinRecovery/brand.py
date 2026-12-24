#!/usr/bin/env python3
# Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: GPL-2.0-only
"""Turns Gravity Installer's source into PureDarwin's: brand.py SOURCE_FOLDER

It changes names people see, the app's identifier and its log names, and says so in every file it touches.
It changes nothing about disks or startup security. The names that the boot chain reads (chosen.gravity, the
gravity folder on the EFI partition) and the program's file name stay. Every edit has to match as often as
expected, so a new version of the installer stops here instead of being half changed.
"""
import pathlib
import re
import sys

NOTICE = "// Changed for PureDarwin in 2026 by addons-gpl/PureDarwinRecovery/brand.py; not Gravity Linux's own version.\n"
NAMES = [
    ("Gravity Linux installer", "PureDarwin installer"),
    ("Gravity Linux", "PureDarwin"),
    ("Gravity Installer", "PureDarwin Installer"),
    ("org.gravitylinux.installer", "org.puredarwin.recovery"),
    ("/var/log/gravity-installer.log", "/var/log/puredarwin-installer.log"),
    ("/var/run/gravity-installer.lock", "/var/run/puredarwin-installer.lock"),
    ("gravity-stage2-launch.log", "puredarwin-stage2-launch.log"),
    ("Gravity Stage 2", "PureDarwin stage 2"),
]
EDITS = {       # file: [(old, new)], each exactly once
    "GravityCore/Models.swift": [
        ('"Creating Linux partitions"', '"Creating the boot partition"'),
        ('"Authorizing the Linux startup policy"', '"Authorizing PureDarwin\'s startup policy"'),
    ],
    "GravityCore/InstallerEngine.swift": [
        ("including its Linux files and settings", "including its files and settings"),
    ],
    "GravityCore/Disk.swift": [
        ('systemLabel.lowercased().contains("gravity") ||',
         'systemLabel.lowercased().contains("gravity") || systemLabel.lowercased().contains("puredarwin") ||'),
    ],
    "GravityCore/Boards/Profiles/J713.swift": [
        ("This board\u2019s installation and hardware support still require device qualification.",
         "PureDarwin is an experiment. Keep a backup of macOS."),
    ],
    "GravityInstaller/InstallerTheme.swift": [       # it would put the building Mac's home folder into the program
        ('URL(fileURLWithPath: #filePath).deletingLastPathComponent().deletingLastPathComponent().deletingLastPathComponent()'
         '.appendingPathComponent("Resources/fonts")', 'resources.appendingPathComponent("fonts")'),
    ],
    "GravityInstaller/TerminalClient.swift": [
        ("\n    Gravity Linux Installer\n", "\n    PureDarwin Installer\n"),
    ],
    "GravityInstaller/GravityApp.swift": [
        ('            Text("gravity").font(T.font(20, .semibold)).tracking(-0.2)\n',
         '            VStack(alignment: .leading, spacing: 4) {\n'
         '                Text("PureDarwin").font(T.font(20, .semibold)).tracking(-0.2)\n'
         '                Text("Based on Gravity" + " Installer").font(T.font(11)).foregroundStyle(T.muted)\n'
         '            }\n'),
    ],
}


def names(line):
    """Only text the program shows or uses: a comment, and with it every copyright line, stays."""
    if line.lstrip().startswith(("//", "#", "*")) or '"' not in line and "echo" not in line:
        return line
    for old, new in NAMES:
        line = line.replace(old, new)
    return line


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    root = pathlib.Path(sys.argv[1]) / "Sources"
    files = sorted(root.rglob("*.swift"))
    if not files:
        sys.exit(f"brand: no Swift files in {root}")
    left, changed = [], 0
    for path in files:
        name, was = str(path.relative_to(root)), path.read_text()
        text = was
        for old, new in EDITS.get(name, []):
            if text.count(old) != 1:
                sys.exit(f"brand: {name}: expected this once, found it {text.count(old)} times: {old!r}")
            text = text.replace(old, new)
        text = "".join(names(line) for line in text.splitlines(keepends=True))
        if text != was:
            first, rest = text.split("\n", 1)
            if "SPDX-License-Identifier: GPL-2.0-only" not in first:
                sys.exit(f"brand: {name} does not start with its licence")
            path.write_text(first + "\n" + NOTICE + rest)
            changed += 1
        for number, line in enumerate(text.splitlines(), 1):
            if re.search(r"Gravity (Linux|Installer)", line) and not line.lstrip().startswith(("//", "#")):
                left.append(f"{name}:{number}: {line.strip()[:120]}")
    missing = set(EDITS) - {str(p.relative_to(root)) for p in files}
    if missing or left:
        sys.exit("brand: " + "\n".join(["not done:", *sorted(missing), *left]))
    print(f"changed {changed} files")


if __name__ == "__main__":
    main()
