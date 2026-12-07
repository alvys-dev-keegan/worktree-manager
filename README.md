<p align="center"><img src="assets/icon.png" width="96" alt="Worktree Manager icon"></p>
<h1 align="center">Worktree Manager</h1>
<p align="center"><b>See which git worktrees are safe to delete, and get your disk space back.</b><br>
A small, fast, local macOS app. No server, no account, nothing leaves your Mac.</p>

<p align="center">
  <img alt="macOS 12+" src="https://img.shields.io/badge/macOS-12%2B-black">
  <img alt="Written in C and Objective-C" src="https://img.shields.io/badge/built%20with-C%20%2B%20Cocoa-blue">
  <img alt="Private" src="https://img.shields.io/badge/status-private-lightgrey">
</p>

Worktrees pile up: every branch, every agent run, and each one can hold gigabytes of `node_modules`.
This app finds them all, tells you which are safe to remove, and does the cleanup with a confirmation first.

## Quick start

```bash
git clone https://github.com/alvys-dev-keegan/worktree-manager.git
cd worktree-manager
./build.sh --install
```

Then open **Worktree Manager** from Spotlight. That's it. It finds your repos on its own.

<details>
<summary><b>First time? What you need installed</b></summary>

- macOS 12 or later
- Xcode command line tools: `xcode-select --install` (once; also gives you `git`)
- The [GitHub CLI](https://cli.github.com), signed in: `brew install gh && gh auth login`
  (used only to look up your pull requests)

The first launch may ask for access to your code folder. Allow it.

</details>

## What you get

| | |
|---|---|
| 🧹 **Cleanup status** | Every worktree is sorted so you can see what is safe to delete at a glance. |
| 📏 **Real sizes** | Disk use is measured in the background and cached, so it stays fast. |
| 🔀 **PR aware** | Looks up each branch's pull request: merged, closed, or still open. |
| 💬 **Claude chats** | See which Claude Code chats ran in a worktree, and resume them in Terminal. |
| ⚙️ **Settings window** | Pick your folders, editor and dependency folders. Press ⌘, |
| 🔒 **Local only** | The only network calls are the `gh` lookups for your pull requests. |

### What the colors mean

| Status | Meaning |
|---|---|
| 🟢 **Safe to remove** | PR merged, or closed with every commit already on a remote. Clean tree. |
| 🔵 **Active** | The PR is still open. |
| 🟠 **Needs review** | No merged PR found, or it has commits that exist on no remote. Look before removing. |
| 🔴 **Has changes** | Uncommitted changes in the working tree. |
| ⚪ **Main checkout** | The repo's primary checkout. Never removable. |
| ⚫ **Prunable** | Git lists it but the folder is gone. |

### Cleaning up

- **Remove** deletes the worktree folder, and optionally its local branch.
- **Free dependencies** deletes only `node_modules`, `.next`, `dist` and similar, and keeps the worktree.
- Group by ticket (`ABC-123` in branch names), by repository, or not at all.
- Select a worktree to see its details, linked chats and a Resume button in the inspector.

> **Is it safe?** Yes, by design. A main checkout can never be removed. A worktree with uncommitted changes needs
> an explicit force. Every delete shows a confirmation with sizes first. Only worktrees git itself lists can be acted on.

## Make it yours

Open **Settings** with **⌘,** or the button at the bottom of the sidebar.

| Setting | What it does |
|---|---|
| Repository folders | Folders searched for git repositories (one level deep). Pick with Choose… or type a path. |
| Editor | The app "Open in editor" launches: VS Code, Cursor, Zed, or any app name. |
| Dependency folders | What "Free dependencies" deletes inside a worktree. |
| Claude command | What Terminal runs to start or resume a chat. |

<details>
<summary><b>Edit the config file by hand</b></summary>

Settings are saved to `~/.worktree-manager/config.json`. Every key is optional:

```json
{
  "roots": ["~/work", "~/oss"],
  "editor": "Cursor",
  "depDirs": ["node_modules", ".next", "dist", "target", ".venv"],
  "claudeCommand": "claude"
}
```

| Key | Meaning | Default |
| --- | --- | --- |
| `roots` | Folders whose subfolders are git repositories. A folder that is itself a repo also counts. `~` works. | `Documents/GitHub`, `GitHub`, `code`, `src`, `dev`, `Developer`, `Projects`, `repos`, `workspace` under your home folder, whichever exist |
| `editor` | Name of the app "Open in editor" launches (anything `open -a` accepts, e.g. `Cursor`, `Zed`, `IntelliJ IDEA`). | `Visual Studio Code` |
| `depDirs` | Folder names "Free dependencies" deletes inside a worktree. Plain names only; paths are ignored. | `node_modules`, `.next`, `.turbo`, `.tscache`, `.angular`, `dist` |
| `claudeCommand` | Command that starts Claude Code in a terminal. | `claude` |

The Claude command is run as typed in Terminal, so treat `config.json` like your shell profile: anyone who can write it can run commands as you.

Environment variables win over the file: `GIT_ROOT` (colon-separated folders) and `WTM_EDITOR`. A file that is not
valid JSON is ignored and the app says so in a banner. After editing the file, choose View ▸ Refresh or relaunch.

Everything the app stores lives in `~/.worktree-manager/` (`config.json`, `sizes.json` with cached sizes,
`links.json` with chat links). Delete that folder and the app to remove every trace.

</details>

## Keyboard shortcuts

| Key | Action |
|---|---|
| ⌘, | Settings |
| ⌘O / ⇧⌘T / ⇧⌘R | Open in editor / Terminal / Finder |
| ⇧⌘N | Start a Claude chat in the worktree |
| ⇧⌘P | Open the pull request |
| ⌘⌫ / ⇧⌘⌫ | Remove / free dependencies |
| ⌘F | Search |
| ⌘1 ⌘2 ⌘3 | Group by ticket / repository / nothing |
| ⌃⌘S / ⌥⌘I | Toggle sidebar / inspector |
| ⌘R | Refresh |

## Something wrong?

<details>
<summary><b>"No Git Repositories Found"</b></summary>
Open Settings (⌘,) and add the folders that contain your repositories.
</details>

<details>
<summary><b>Pull request status is missing, or there is a banner about <code>gh</code></b></summary>
Run <code>gh auth status</code>, then <code>gh auth login</code>. Repos that <code>gh</code> cannot read are named in the banner and their worktrees show as "Needs review".
</details>

<details>
<summary><b>macOS asks for folder access after every rebuild</b></summary>
Run <code>./scripts/setup-signing.sh</code> once (see "Signing" below).
</details>

<details>
<summary><b>The app won't open after I got it from someone else</b></summary>
It is not notarized. Build it yourself, or right-click ▸ Open once, or run
<code>xattr -dr com.apple.quarantine "/Applications/Worktree Manager.app"</code>.
</details>

<details>
<summary><b>"Could not open &lt;editor&gt;"</b></summary>
Check the Editor in Settings. It must match an installed app's name.
</details>

## Uninstall

```bash
scripts/uninstall.sh            # remove the app and its caches, keep your settings
scripts/uninstall.sh --purge    # also delete ~/.worktree-manager
scripts/uninstall.sh --signing  # also delete the local signing identity
scripts/uninstall.sh --dry-run  # show what would be removed
```

Your repositories and worktrees are never touched.

<details>
<summary><b>Sharing the app with teammates</b></summary>

Building from source (Quick start) is the simplest path. To hand over a ready-made app instead:

```bash
./build.sh --zip     # writes dist/Worktree-Manager.zip
```

Without a paid Apple Developer certificate the app is ad-hoc signed, so each recipient approves it once (see
"The app won't open"). To remove that step, sign with your team's certificate and notarize it:

```bash
SIGN_IDENTITY="Developer ID Application: Your Team (ABCDE12345)" ./build.sh --zip
xcrun notarytool submit dist/Worktree-Manager.zip --keychain-profile <profile> --wait
```

`BUNDLE_ID` and `VERSION` can be set the same way.

</details>

<details>
<summary><b>Signing (optional, per developer)</b></summary>

`./scripts/setup-signing.sh` creates a self-signed identity ("Worktree Manager Local") in its own keychain
(`~/Library/Keychains/worktree-manager-signing.keychain-db`, password in `~/.worktree-manager/signing.pw`), so your
login keychain is never touched. `build.sh` then signs with it, which keeps the app's identity the same across
rebuilds so macOS remembers permissions. It is only meant for your own Mac. To reset, run
`scripts/uninstall.sh --signing` and run the setup script again.

</details>

<details>
<summary><b>For developers</b></summary>

```
c/src/core.c       worktrees, PR lookup, sizes, chat parsing, actions, configuration
c/src/util.c       strings, subprocesses, thread pool, JSON reader and writer
c/src/main.m       window, WebView, app:// request routing, menu bar
c/tests/e2e.sh     end-to-end test against a throwaway repo and a fake HOME
ui/index.html      the interface (plain HTML/JS, shipped inside the app)
bench/             benchmark script and recorded results
assets/            icon generator
```

```bash
make -C c          # build c/build/worktree-manager
make -C c test     # end-to-end checks; touches nothing outside a temp folder
```

The binary can also be driven from a shell, which is handy for debugging:

```bash
worktree-manager --state-only          # the JSON the UI reads for worktrees
worktree-manager --chats-only          # ... and for chats
worktree-manager --action open '{"path":"/tmp","app":"finder"}'   # run any API action
```

`WTM_THREADS` sets the size of the git/gh worker pool (default 12). `WTM_NOCACHE=1` ignores cached sizes.

### Performance

The app was first written in Rust and then rewritten in C (the Rust source is in git history before the commit that removed `rust/`). Measured on one development machine, median of 5 runs, with 40 worktrees, 73 chats and 685 MB of transcripts:

| | Rust | C |
| --- | --- | --- |
| Chat parsing, wall / peak memory | 0.50 s / 488 MB | 0.51 s / 22 MB |
| Worktree state, wall | 7.29 s | 6.76 s |
| Full size recompute, wall | 105 s | 100 s |

Nearly all the time is `git status` and filesystem walks, so the language matters little there. The memory drop
comes from streaming transcripts line by line instead of loading them whole. Raw runs are in `bench/`.

</details>
