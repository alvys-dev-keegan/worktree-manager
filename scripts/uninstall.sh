#!/usr/bin/env bash
# Removes Worktree Manager from this Mac.
#
#   scripts/uninstall.sh              remove the app and its caches (keeps your settings)
#   scripts/uninstall.sh --purge      also delete ~/.worktree-manager (config.json, cached sizes, chat links)
#   scripts/uninstall.sh --signing    also delete the local signing identity made by setup-signing.sh
#   scripts/uninstall.sh --dry-run    print what would be removed, change nothing
#
# Your git repositories and worktrees are never touched.
set -euo pipefail

BUNDLE_ID="${BUNDLE_ID:-com.local.worktree-manager}"
APP="Worktree Manager.app"
PURGE=0; SIGNING=0; DRY=0
for a in "$@"; do
  case "$a" in
    --purge) PURGE=1 ;;
    --signing) SIGNING=1 ;;
    --dry-run) DRY=1 ;;
    -h|--help) sed -n '2,9p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "Unknown option: $a (try --help)" >&2; exit 2 ;;
  esac
done
[ "$(uname)" = Darwin ] || { echo "This is a macOS app." >&2; exit 1; }
[ -n "${HOME:-}" ] && [ "$HOME" != "/" ] || { echo "HOME is not set." >&2; exit 1; }

removed=0
remove() { # remove <path>: delete a file or folder if it exists
  [ -e "$1" ] || [ -L "$1" ] || return 0
  removed=1
  if [ "$DRY" = 1 ]; then echo "would remove $1"; else rm -rf -- "$1"; echo "removed $1"; fi
}

# Quit it first so the files are not in use.
if pgrep -x WorktreeManager >/dev/null 2>&1; then
  if [ "$DRY" = 1 ]; then echo "would quit Worktree Manager"
  else osascript -e 'tell application "Worktree Manager" to quit' >/dev/null 2>&1 || pkill -x WorktreeManager || true; sleep 1; echo "quit Worktree Manager"; fi
fi

remove "/Applications/$APP"
remove "$HOME/Applications/$APP"

# Per-app data macOS keeps for the bundle id (saved window state, WebKit storage, caches, preferences).
remove "$HOME/Library/Saved Application State/$BUNDLE_ID.savedState"
remove "$HOME/Library/WebKit/$BUNDLE_ID"
remove "$HOME/Library/Caches/$BUNDLE_ID"
remove "$HOME/Library/HTTPStorages/$BUNDLE_ID"
remove "$HOME/Library/Preferences/$BUNDLE_ID.plist"

if [ "$PURGE" = 1 ]; then
  remove "$HOME/.worktree-manager"
elif [ -d "$HOME/.worktree-manager" ]; then
  echo "kept $HOME/.worktree-manager (settings and cached sizes); use --purge to delete it"
fi

if [ "$SIGNING" = 1 ]; then
  KC="$HOME/Library/Keychains/worktree-manager-signing.keychain-db"
  if [ -e "$KC" ]; then
    removed=1
    if [ "$DRY" = 1 ]; then echo "would delete keychain $KC"
    else security delete-keychain "$KC" >/dev/null 2>&1 || rm -f -- "$KC"; echo "deleted keychain $KC"; fi
  fi
fi

[ "$removed" = 1 ] || echo "Nothing to remove: Worktree Manager is not installed."
[ "$DRY" = 1 ] && echo "(dry run: nothing was changed)" || true
