#!/bin/sh
# Build and run the Swift CoreBluetooth clock client without extra dependencies.
set -eu
tools=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
build=$(mktemp -d "${TMPDIR:-/tmp}/gudu-clock.XXXXXX")
trap 'rm -rf "$build"' EXIT HUP INT TERM
cat > "$build/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleIdentifier</key>
    <string>org.lin-drives.gudu-clock</string>
    <key>CFBundleName</key>
    <string>GuDu Clock</string>
    <key>NSBluetoothAlwaysUsageDescription</key>
    <string>在咕嘟主动开启校时窗口时发送 Mac 当前的本地时间。</string>
</dict>
</plist>
PLIST
/usr/bin/swiftc -module-cache-path "$build" -framework CoreBluetooth \
  -Xlinker -sectcreate -Xlinker __TEXT -Xlinker __info_plist -Xlinker "$build/Info.plist" \
  "$tools/gudu-clock.swift" -o "$build/gudu-clock"
"$build/gudu-clock" "$@"
