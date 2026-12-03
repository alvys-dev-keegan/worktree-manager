#!/bin/bash
# Builds "Worktree Manager.app" into ./dist (C by default; IMPL=rust builds the Rust version). Pass --install to copy it to /Applications.
set -euo pipefail
cd "$(dirname "$0")"
IMPL="${IMPL:-c}"
case "$IMPL" in
  c) make -C c >/dev/null; BIN=c/build/worktree-manager ;;
  rust) (cd rust && cargo build --release); BIN=rust/target/release/worktree-manager ;;
  *) echo "IMPL must be c or rust" >&2; exit 1 ;;
esac
APP="dist/Worktree Manager.app"
rm -rf "$APP"; mkdir -p "$APP/Contents/MacOS"
cp "$BIN" "$APP/Contents/MacOS/WorktreeManager"
mkdir -p "$APP/Contents/Resources" && cp ui/index.html "$APP/Contents/Resources/index.html"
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
# Sign with a stable local identity so macOS keeps granting the same permissions across rebuilds.
# One-time setup: ./scripts/setup-signing.sh. Without it the app gets an ad-hoc signature and macOS
# re-asks for permissions (e.g. Documents access) after every build.
SIGN_ID="${SIGN_ID:-Worktree Manager Local}"
SIGN_KC="$HOME/Library/Keychains/worktree-manager-signing.keychain-db"
# Self-signed identities are only found by hash, not by name.
SIGN_HASH=""
[ -f "$SIGN_KC" ] && SIGN_HASH=$(security find-identity -p codesigning "$SIGN_KC" | awk -v n="\"$SIGN_ID\"" 'index($0, n) { print $2; exit }')
if [ -n "$SIGN_HASH" ]; then
  security unlock-keychain -p "$(cat "$HOME/.worktree-manager/signing.pw")" "$SIGN_KC"
  # codesign only sees identities in the keychain search list: add ours for this step, then restore the list.
  KCS=(); while IFS= read -r l; do KCS+=("$l"); done < <(security list-keychains -d user | sed 's/^[[:space:]]*"//; s/"$//')
  trap 'security list-keychains -d user -s "${KCS[@]}"' EXIT
  security list-keychains -d user -s "${KCS[@]}" "$SIGN_KC"
  codesign --force --deep --sign "$SIGN_HASH" --identifier com.local.worktree-manager "$APP"
  echo "Signed with \"$SIGN_ID\""
else
  echo "WARNING: no signing identity; run ./scripts/setup-signing.sh. Using an ad-hoc signature." >&2
  codesign --force --deep --sign - "$APP" >/dev/null 2>&1 || true
fi
echo "Built $APP"
if [ "${1:-}" = "--install" ]; then
  rm -rf ~/Applications/"Worktree Manager.app"
  rm -rf "/Applications/Worktree Manager.app" && cp -R "$APP" /Applications/
  touch "/Applications/Worktree Manager.app"
  echo "Installed to /Applications/Worktree Manager.app"
fi
