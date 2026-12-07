#!/bin/bash
# Builds "Worktree Manager.app" into ./dist.
#
#   ./build.sh            build the app
#   ./build.sh --install  also install it (/Applications, or ~/Applications when that is not writable)
#   ./build.sh --zip      also write dist/Worktree-Manager.zip to hand to someone
#
# Environment:
#   SIGN_IDENTITY    codesign identity to use, e.g. "Developer ID Application: Your Team (ABCDE12345)"
#   BUNDLE_ID        bundle identifier (default com.local.worktree-manager)
#   VERSION          version string (default: git describe, else 2.0)
#   INSTALL_DIR      where --install copies the app
set -euo pipefail
cd "$(dirname "$0")"

INSTALL=0 ZIP=0
for a in "$@"; do
  case "$a" in
    --install) INSTALL=1 ;;
    --zip) ZIP=1 ;;
    -h|--help) sed -n '2,13p' "$0"; exit 0 ;;
    *) echo "Unknown option: $a" >&2; exit 1 ;;
  esac
done

[ "$(uname)" = "Darwin" ] || { echo "Worktree Manager is a macOS app." >&2; exit 1; }
if ! xcode-select -p >/dev/null 2>&1; then
  echo "Build tools are missing. Install them once with:  xcode-select --install" >&2; exit 1
fi
make -C c >/dev/null
BIN=c/build/worktree-manager

BUNDLE_ID="${BUNDLE_ID:-com.local.worktree-manager}"
VERSION="${VERSION:-$(git describe --tags --always 2>/dev/null || echo 2.0)}"
APP="dist/Worktree Manager.app"
rm -rf "$APP"; mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
cp "$BIN" "$APP/Contents/MacOS/WorktreeManager"
cp ui/index.html "$APP/Contents/Resources/index.html"

# Icon: render the PNG, then build the multi-size .icns. Falls back to the committed PNG without swiftc.
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
if command -v swiftc >/dev/null 2>&1 && swiftc -O -o "$W/make-icon" assets/make-icon.swift 2>/dev/null; then
  "$W/make-icon" assets/icon.png
fi
if [ -f assets/icon.png ]; then
  mkdir -p "$W/icon.iconset"
  for s in 16 32 128 256 512; do
    sips -z $s $s assets/icon.png --out "$W/icon.iconset/icon_${s}x${s}.png" >/dev/null
    sips -z $((s*2)) $((s*2)) assets/icon.png --out "$W/icon.iconset/icon_${s}x${s}@2x.png" >/dev/null
  done
  iconutil -c icns "$W/icon.iconset" -o "$APP/Contents/Resources/AppIcon.icns"
fi

cat > "$APP/Contents/Info.plist" <<PL
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleName</key><string>Worktree Manager</string>
<key>CFBundleDisplayName</key><string>Worktree Manager</string>
<key>CFBundleIdentifier</key><string>$BUNDLE_ID</string>
<key>CFBundleIconFile</key><string>AppIcon</string>
<key>CFBundleExecutable</key><string>WorktreeManager</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>CFBundleShortVersionString</key><string>$VERSION</string>
<key>LSMinimumSystemVersion</key><string>12.0</string>
<key>NSHighResolutionCapable</key><true/>
</dict></plist>
PL

# ---------- signing ----------
# 1. SIGN_IDENTITY, if set (use a real certificate to share the app without Gatekeeper warnings).
# 2. The local identity from ./scripts/setup-signing.sh, if you ran it. It keeps the app's identity stable across
#    rebuilds, so macOS remembers permissions such as access to the Documents folder.
# 3. Otherwise an ad-hoc signature; macOS may ask for folder access again after each rebuild.
SIGN_KC="$HOME/Library/Keychains/worktree-manager-signing.keychain-db"
LOCAL_ID="Worktree Manager Local"
if [ -n "${SIGN_IDENTITY:-}" ]; then
  OPTS=(); case "$SIGN_IDENTITY" in "Developer ID"*) OPTS=(--options runtime --timestamp) ;; esac
  codesign --force --deep "${OPTS[@]}" --sign "$SIGN_IDENTITY" --identifier "$BUNDLE_ID" "$APP"
  echo "Signed with \"$SIGN_IDENTITY\""
elif [ -f "$SIGN_KC" ] && [ -f "$HOME/.worktree-manager/signing.pw" ] &&
     HASH=$(security find-identity -p codesigning "$SIGN_KC" | awk -v n="\"$LOCAL_ID\"" 'index($0, n) { print $2; exit }') && [ -n "$HASH" ]; then
  security unlock-keychain -p "$(cat "$HOME/.worktree-manager/signing.pw")" "$SIGN_KC"
  # codesign only sees identities in the keychain search list: add ours for this step, then restore the list.
  KCS=(); while IFS= read -r l; do KCS+=("$l"); done < <(security list-keychains -d user | sed 's/^[[:space:]]*"//; s/"$//')
  trap 'security list-keychains -d user -s "${KCS[@]}"; rm -rf "$W"' EXIT
  security list-keychains -d user -s "${KCS[@]}" "$SIGN_KC"
  codesign --force --deep --sign "$HASH" --identifier "$BUNDLE_ID" "$APP"
  echo "Signed with the local identity \"$LOCAL_ID\""
else
  codesign --force --deep --sign - "$APP" >/dev/null 2>&1 || true
  echo "Ad-hoc signed. Run ./scripts/setup-signing.sh once if macOS keeps asking for folder access after rebuilds."
fi
echo "Built $APP ($VERSION)"

if [ "$ZIP" = 1 ]; then
  rm -f dist/Worktree-Manager.zip
  ditto -c -k --keepParent "$APP" dist/Worktree-Manager.zip
  echo "Wrote dist/Worktree-Manager.zip"
fi

if [ "$INSTALL" = 1 ]; then
  DEST="${INSTALL_DIR:-}"
  if [ -z "$DEST" ]; then
    if [ -w /Applications ]; then DEST=/Applications; else DEST="$HOME/Applications"; fi
  fi
  mkdir -p "$DEST"
  rm -rf "$DEST/Worktree Manager.app"
  cp -R "$APP" "$DEST/"
  touch "$DEST/Worktree Manager.app"
  echo "Installed to $DEST/Worktree Manager.app"
fi
