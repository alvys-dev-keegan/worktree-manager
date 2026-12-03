# Worktree Manager

A small macOS app for cleaning up git worktrees and keeping track of the Claude Code chats tied to them.
Written in C: a pure-C core plus a small Objective-C shell that hosts a `WKWebView` and the native menu bar. The
interface is plain HTML/JS shipped inside the app bundle. No Node, no local server, no open port. The earlier Rust
version is kept in `rust/` for comparison and builds with `IMPL=rust ./build.sh`.

## What it does

- Finds every git repo directly under `~/Documents/GitHub` (override with `GIT_ROOT`) and lists all of its worktrees.
- Shows size, last commit, PR state and linked chats for each, and measures disk use in the background.
- Sorts each worktree into a status so you can see what is safe to delete:

| Status | Rule |
| --- | --- |
| Main checkout | The repo's primary checkout. Never removable. |
| Has changes | Uncommitted changes in the working tree. |
| Safe to remove | PR merged, or PR closed with every commit already on a remote. Clean tree. |
| Active | PR still open. |
| Needs review | No merged PR found, or commits that exist on no remote. Check before removing. |
| Prunable | Git lists it but the folder is gone. |

- **Remove** deletes the worktree folder and, for safe ones, the local branch. **Free deps** deletes only
  `node_modules`, `.next`, `.turbo`, `.tscache`, `.angular` and `dist`, which is most of the space, and keeps the worktree.
- **Chats** tab lists your Claude sessions (`~/.claude/projects`). A chat is linked to a worktree when its transcript
  mentions the worktree's path; override it from the dropdown. Links are stored in `~/.worktree-manager/links.json`.
  Resume opens Terminal in the folder the chat started in.

Safety: removal never touches a main checkout, a worktree with uncommitted changes needs an explicit force, and
every delete shows a confirmation with sizes first.

## Requirements

macOS 12+, `git`, and `gh` signed in (`gh auth status`) for PR state. Repos that `gh` cannot read are named in a
banner and their worktrees show as "Needs review".

## Build and install

```bash
./build.sh            # builds dist/Worktree Manager.app (C)
./build.sh --install  # also copies it to /Applications
IMPL=rust ./build.sh  # the Rust version instead
```

Needs the Xcode command line tools (`clang`). No third-party libraries.

The icon is drawn by `assets/make-icon.swift` during the build.

## Signing

Run `./scripts/setup-signing.sh` once. It creates a self-signed code-signing identity ("Worktree Manager Local") in its
own keychain (`~/Library/Keychains/worktree-manager-signing.keychain-db`, password in `~/.worktree-manager/signing.pw`),
so your login keychain and password are never touched. `build.sh` signs with it, which keeps the app's identity the same
across rebuilds, so macOS remembers permissions such as access to the Documents folder. Without the identity the app gets
an ad-hoc signature and macOS asks again after every build. The certificate is self-signed, so it is only meant for this
Mac; it is valid for 10 years. To reset, delete that keychain and the `signing.pw` file and run the script again.

## Layout

```
c/src/core.c       worktrees, PR lookup, sizes, chat parsing, actions
c/src/util.c       strings, subprocesses, thread pool, JSON reader and writer
c/src/main.m       window, WebView, app:// request routing, menu bar
ui/index.html      the interface, shared by both versions
rust/              the earlier Rust version
bench/             bench.sh and recorded results (Rust vs C)
assets/            icon generator
```

Debugging from a shell (the binary inside the app, or `c/build/worktree-manager`):

```bash
worktree-manager --state-only          # the JSON the UI reads for worktrees
worktree-manager --chats-only          # ... and for chats
worktree-manager --action open '{"path":"/tmp","app":"finder"}'   # run any API action
```

`WTM_THREADS` sets the size of the git/gh worker pool (default 12). `WTM_NOCACHE=1` ignores cached sizes.

## Performance

Measured on the author's machine (median of 5 runs; 40 worktrees, 73 chats, 685 MB of transcripts):

| | Rust | C |
| --- | --- | --- |
| Chat parsing, wall / peak memory | 0.50 s / 488 MB | 0.51 s / 22 MB |
| Worktree state, wall | 7.29 s | 6.76 s |
| Full size recompute, wall | 105 s | 100 s |

Almost all of the time is `git status` and filesystem walks, so the language matters little there. The memory
drop comes from streaming transcripts line by line instead of loading them whole. Raw runs are in `bench/`.

## Keyboard

| Key | Action |
| --- | --- |
| ⌘O / ⇧⌘T / ⇧⌘R | Open in VS Code / Terminal / Finder |
| ⇧⌘N | Start a Claude chat in the worktree |
| ⇧⌘P | Open the pull request |
| ⌘⌫ / ⇧⌘⌫ | Remove / free dependencies |
| ⌘F | Search |
| ⌘1 ⌘2 ⌘3 | Group by ticket / repository / nothing |
| ⌃⌘S / ⌥⌘I | Toggle sidebar / inspector |
| ⌘R | Refresh |
