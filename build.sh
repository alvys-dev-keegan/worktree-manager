#!/bin/bash
# Builds "Worktree Manager.app" from the Rust crate into ./dist. Pass --install to copy it to ~/Applications.
set -euo pipefail
cd "$(dirname "$0")"
(cd rust && cargo build --release)
APP="dist/Worktree Manager.app"
rm -rf "$APP"; mkdir -p "$APP/Contents/MacOS"
cp rust/target/release/worktree-manager "$APP/Contents/MacOS/WorktreeManager"
# Icon: render the PNG, then build the multi-size .icns
mkdir -p "$APP/Contents/Resources" /tmp/wtm-icon.iconset
swiftc -O -o /tmp/wtm-make-icon assets/make-icon.swift && /tmp/wtm-make-icon assets/icon.png
for s in 16 32 128 256 512; do
  sips -z $s $s assets/icon.png --out /tmp/wtm-icon.iconset/icon_${s}x${s}.png >/dev/null
  sips -z $((s*2)) $((s*2)) assets/icon.png --out /tmp/wtm-icon.iconset/icon_${s}x${s}@2x.png >/dev/null
done
iconutil -c icns /tmp/wtm-icon.iconset -o "$APP/Contents/Resources/AppIcon.icns"
rm -rf /tmp/wtm-icon.iconset
cat > "$APP/Contents/Info.plist" <<PL
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleName</key><string>Worktree Manager</string>
<key>CFBundleDisplayName</key><string>Worktree Manager</string>
<key>CFBundleIdentifier</key><string>com.local.worktree-manager</string>
<key>CFBundleIconFile</key><string>AppIcon</string>
<key>CFBundleExecutable</key><string>WorktreeManager</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>CFBundleShortVersionString</key><string>2.0</string>
<key>LSMinimumSystemVersion</key><string>12.0</string>
<key>NSHighResolutionCapable</key><true/>
</dict></plist>
PL
codesign --force --deep --sign - "$APP" >/dev/null 2>&1 || true
echo "Built $APP"
if [ "${1:-}" = "--install" ]; then
  rm -rf ~/Applications/"Worktree Manager.app"
  rm -rf "/Applications/Worktree Manager.app" && cp -R "$APP" /Applications/
  touch "/Applications/Worktree Manager.app"
  echo "Installed to /Applications/Worktree Manager.app"
fi
