#!/bin/sh
# Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
# Tests the app without root and without disks: test.sh [PICTURE_FOLDER]
set -eu
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
swiftc -swift-version 6 -parse-as-library -target arm64-apple-macos14.0 -module-name InstallerTests \
    "$here/Tool.swift" "$here/Installer.swift" "$here/Views.swift" "$here/test.swift" -o "$work/test"
perl -e 'alarm 50; exec @ARGV' "$work/test" "$@"
