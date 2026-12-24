#!/bin/sh
# Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: GPL-2.0-only
# Builds "PureDarwin Recovery.app" from Gravity Installer's source: build.sh ICON.icns OUTPUT_FOLDER
# GRAVITY_INSTALLER_SRC names a clone to use instead of fetching one. Needs git and Apple's command line tools.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
icon=$1
out=$2
version=0.1.8       # the version that has installed a MacBook Air M4
commit=df38c45469b176708b0607e4a750de3bf568b23d
cache=${XDG_CACHE_HOME:-$HOME/.cache}/puredarwin
source=${GRAVITY_INSTALLER_SRC:-$cache/gravity-installer}
if ! git -C "$source" cat-file -e "$commit^{commit}" 2>/dev/null; then
    mkdir -p "$cache"
    git -c advice.detachedHead=false clone -q --branch "$version" https://github.com/GravityLinux/installer "$source"
fi
work=$cache/recovery-build      # kept, so that the next build only compiles what changed
rm -rf "$work/new"
mkdir -p "$work/new" "$work/source"
git -C "$source" archive "$commit" Package.swift Plugins Resources Sources LICENSE README.md VERSION tools tests | tar -xf - -C "$work/new"
python3 "$here/brand.py" "$work/new"
rsync -a --checksum --delete "$work/new/" "$work/source/"
rm -rf "$work/new"
swift build -c release --arch arm64 --product gravity-installer --package-path "$work/source" --scratch-path "$work/build" \
    > "$work/build.log" 2>&1 || { tail -30 "$work/build.log" >&2; exit 1; }

app="$out/PureDarwin Recovery.app"
rm -rf "$app"
mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources"
cp "$work/build/release/gravity-installer" "$app/Contents/MacOS/"
cp "$icon" "$app/Contents/Resources/logo.icns"
cp -R "$work/source/Resources/fonts" "$work/source/LICENSE" "$app/Contents/Resources/"
# the GPL wants the source to come with the program
tar -czf "$app/Contents/Resources/source.tar.gz" -C "$work/source" Package.swift Plugins Resources Sources LICENSE VERSION tools \
    -C "$here" brand.py build.sh
plist="$app/Contents/Info.plist"
cp "$work/source/Resources/Info.plist" "$plist"
/usr/libexec/PlistBuddy -c "Set :CFBundleIdentifier org.puredarwin.recovery" -c "Set :CFBundleShortVersionString $version" \
    -c "Set :CFBundleVersion 1" -c "Add :GravityRelease string $version-puredarwin" -c "Add :GravityRevision string $commit" "$plist"
for key in CFBundleName CFBundleDisplayName; do
    /usr/libexec/PlistBuddy -c "Set :$key PureDarwin Recovery" "$plist"
done
/usr/libexec/PlistBuddy -c "Set :CFBundleIconFile logo.icns" -c "Delete :NSLocalNetworkUsageDescription" "$plist"
# signed outside the bundle: the installer adds its own files next to the program later, so there is no seal over them
cp "$app/Contents/MacOS/gravity-installer" "$work/sign-me"
strip -S "$work/sign-me"        # its debug notes name the building Mac's folders
codesign --force --sign - --identifier org.puredarwin.recovery "$work/sign-me"
mv "$work/sign-me" "$app/Contents/MacOS/gravity-installer"
"$app/Contents/MacOS/gravity-installer" --version
