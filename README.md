# Worktree Manager

A small macOS app for cleaning up git worktrees and keeping track of the Claude Code chats tied to them.
Built in Rust ([wry](https://github.com/tauri-apps/wry) + [tao](https://github.com/tauri-apps/tao) for the
native window), with a plain HTML/JS interface compiled into the binary. No Node, no local server, no open port.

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
./build.sh            # builds dist/Worktree Manager.app
./build.sh --install  # also copies it to /Applications
```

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
rust/src/core.rs     worktrees, PR lookup, sizes, chat parsing, actions
rust/src/main.rs     window, menu, in-process request routing
rust/ui/index.html   the interface (embedded into the binary)
assets/              icon generator
```

`rust/target/release/worktree-manager --state` prints the JSON the UI reads, which is handy for debugging.

## Keyboard

`/` search · `R` refresh · `Esc` close the open panel or dialog
