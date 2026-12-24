#!/bin/sh
# Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
# Builds "PureDarwin Installer.app" with Apple's command line tools: build.sh [OUTPUT_FOLDER]
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-"$here/../../../out-j713"}
mkdir -p "$out"
app="$out/PureDarwin Installer.app"
work=$(mktemp -d)
new="$work/app"
mkdir -p "$new/Contents/MacOS" "$new/Contents/Resources/tool"
swiftc -O -swift-version 6 -parse-as-library -target arm64-apple-macos14.0 -module-name PureDarwinInstaller \
    "$here/Tool.swift" "$here/Engine.swift" "$here/Installer.swift" "$here/Views.swift" "$here/App.swift" -o "$new/Contents/MacOS/PureDarwinInstaller"
swiftc "$here/icon.swift" -o "$work/icon"
"$work/icon" "$work/AppIcon.iconset"
iconutil -c icns "$work/AppIcon.iconset" -o "$new/Contents/Resources/AppIcon.icns"
# the part that changes partitions and finishes in Recovery: a GPL program of its own, with its source inside
"$here/../../../addons-gpl/PureDarwinRecovery/build.sh" "$new/Contents/Resources/AppIcon.icns" "$new/Contents/Resources"
cp "$here/Info.plist" "$new/Contents/"
cp "$here/../pdm4.py" "$here/../bootlogo.py" "$here/../pdfetch.py" "$here/../tpfw.py" "$here/../wififw.py" "$new/Contents/Resources/tool/"
cp "$here/../LICENSING.md" "$here/../../../LICENSES/MPL-2.0.txt" "$here/../../../LICENSES/BSD-2-Clause.txt" "$new/Contents/Resources/"
codesign --force --sign - "$new"
rm -rf "$app"
mv "$new" "$app"
rm -rf "$work"
echo "$app"
