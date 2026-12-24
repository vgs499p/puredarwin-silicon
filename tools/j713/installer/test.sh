#!/bin/sh
# Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
# Tests the app without root and without disks: test.sh [PICTURE_FOLDER]
# ENGINE=PATH/gravity-installer also runs the real engine in its demo mode, which has no disks either.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
swiftc -swift-version 6 -parse-as-library -target arm64-apple-macos14.0 -module-name InstallerTests \
    "$here/Tool.swift" "$here/Engine.swift" "$here/Installer.swift" "$here/Views.swift" "$here/test.swift" -o "$work/test"
if [ $# -gt 0 ]; then       # the pictures show the app's own icon
    swiftc "$here/icon.swift" -o "$work/icon"
    "$work/icon" "$work/AppIcon.iconset"
    set -- "$1" "$work/AppIcon.iconset/icon_256x256.png"
fi
perl -e 'alarm 50; exec @ARGV' "$work/test" "$@"
