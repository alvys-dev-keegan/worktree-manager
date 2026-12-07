# Worktree Manager

A small macOS app for cleaning up git worktrees and keeping track of the Claude Code chats tied to them.
Worktrees pile up (every branch, every agent run) and each one can hold gigabytes of `node_modules`. This shows
which ones are safe to delete, how much space they take, and which chats belong to them.

No server, no account, nothing leaves your machine except the `gh` calls that look up your pull requests.

## What it does

- Finds the git repositories in your code folders and lists every worktree of each.
- Shows size, last commit, pull request state and linked chats for each, and measures disk use in the background.
- Sorts each worktree into a status so you can see what is safe to delete:

| Status | Rule |
| --- | --- |
| Main checkout | The repo's primary checkout. Never removable. |
| Has changes | Uncommitted changes in the working tree. |
| Safe to remove | PR merged, or PR closed with every commit already on a remote. Clean tree. |
| Active | PR still open. |
| Needs review | No merged PR found, or commits that exist on no remote. Check before removing. |
| Prunable | Git lists it but the folder is gone. |

- **Remove** deletes the worktree folder and optionally its local branch. **Free dependencies** deletes only
  dependency folders (`node_modules`, `.next`, `dist` and similar, configurable) and keeps the worktree.
- **Chats** lists your Claude Code sessions (`~/.claude/projects`). A chat is linked to a worktree when its transcript
  mentions the worktree's path; override it from the dropdown. Resume opens Terminal where the chat started.
- Group by ticket (`ABC-123` style names in branches), by repository, or not at all.

**Safety:** removal never touches a main checkout, a worktree with uncommitted changes needs an explicit force, and
every delete shows a confirmation with sizes first. Only worktrees git itself lists can be acted on.

## Install

You need macOS 12 or later and:

- the Xcode command line tools: `xcode-select --install` (once)
- `git`, which comes with those tools
- the [GitHub CLI](https://cli.github.com), signed in: `brew install gh && gh auth login`

Then, from this folder:

```bash
./build.sh --install
```

That builds the app and copies it to `/Applications` (or `~/Applications` if you cannot write there). Open it from
Spotlight as "Worktree Manager". The first launch may ask for access to your code folder; allow it.

Repos that `gh` cannot read are named in a banner and their worktrees show as "Needs review".

## Configure

It works without configuration: it scans these folders in your home directory if they exist (`Documents/GitHub`,
`GitHub`, `code`, `src`, `dev`, `Developer`, `Projects`, `repos`, `workspace`) and looks one level down for repos.
To change that, open **Settings** (⌘, or the button at the bottom of the sidebar): add repository folders, pick your
editor, edit the dependency folders and the Claude command. Changes apply immediately and are saved to
`~/.worktree-manager/config.json`, which you can also edit by hand. Every key is optional:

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
| `roots` | Folders whose subfolders are git repositories. A folder that is itself a repo also counts. `~` works. | the folders above that exist |
| `editor` | Name of the app "Open in editor" launches (anything `open -a` accepts, e.g. `Cursor`, `Zed`, `IntelliJ IDEA`). | `Visual Studio Code` |
| `depDirs` | Folder names "Free dependencies" deletes inside a worktree. Plain names only; paths are ignored. | `node_modules`, `.next`, `.turbo`, `.tscache`, `.angular`, `dist` |
| `claudeCommand` | Command that starts Claude Code in a terminal. | `claude` |

The Claude command is run as typed in Terminal, so treat `config.json` like your shell profile: anyone who can write it can run commands as you.

Environment variables win over the file: `GIT_ROOT` (colon-separated folders) and `WTM_EDITOR`. A file that is not
valid JSON is ignored and the app says so in a banner. After editing the file, choose View ▸ Refresh or relaunch.

Everything the app stores lives in `~/.worktree-manager/` (`config.json`, `sizes.json` with cached sizes,
`links.json` with manual chat links). Delete that folder and the app to remove every trace.

## Uninstall

```sh
scripts/uninstall.sh            # remove the app and its caches, keep your settings
scripts/uninstall.sh --purge    # also delete ~/.worktree-manager
scripts/uninstall.sh --signing  # also delete the local signing identity
scripts/uninstall.sh --dry-run  # show what would be removed
```

Your repositories and worktrees are never touched.

## Troubleshooting

| Symptom | Fix |
| --- | --- |
| "No Git Repositories Found" | Open Settings (⌘,) and add the folders that contain your repositories. |
| Pull request status missing, banner about `gh` | `gh auth status`; then `gh auth login`. |
| macOS asks for folder access after every rebuild | Run `./scripts/setup-signing.sh` once (see Signing). |
| App will not open after you got it from someone else | It is not notarized. Build it yourself, or right-click ▸ Open once, or `xattr -dr com.apple.quarantine "/Applications/Worktree Manager.app"`. |
| "Could not open <editor>" | Check the app name in `editor`; it must match an installed app. |

## Sharing the app

Building from source (above) is the simplest path for teammates. To hand over a ready-made app instead:

```bash
./build.sh --zip     # writes dist/Worktree-Manager.zip
```

Without a paid Apple Developer certificate the app is ad-hoc signed, so each recipient has to approve it once
(Troubleshooting above). To remove that step, sign with your team's certificate and notarize it:

```bash
SIGN_IDENTITY="Developer ID Application: Your Team (ABCDE12345)" ./build.sh --zip
xcrun notarytool submit dist/Worktree-Manager.zip --keychain-profile <profile> --wait
```

`BUNDLE_ID` and `VERSION` can be set the same way.

## Signing (optional, per developer)

`./scripts/setup-signing.sh` creates a self-signed identity ("Worktree Manager Local") in its own keychain
(`~/Library/Keychains/worktree-manager-signing.keychain-db`, password in `~/.worktree-manager/signing.pw`), so your
login keychain is never touched. `build.sh` then signs with it, which keeps the app's identity the same across
rebuilds so macOS remembers permissions. It is only meant for your own Mac. To reset, delete that keychain and the
`signing.pw` file and run the script again.

## Development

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
make -C c test     # 17 end-to-end checks; touches nothing outside a temp folder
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

## Keyboard

| Key | Action |
| --- | --- |
| ⌘O / ⇧⌘T / ⇧⌘R | Open in editor / Terminal / Finder |
| ⇧⌘N | Start a Claude chat in the worktree |
| ⇧⌘P | Open the pull request |
| ⌘⌫ / ⇧⌘⌫ | Remove / free dependencies |
| ⌘F | Search |
| ⌘1 ⌘2 ⌘3 | Group by ticket / repository / nothing |
| ⌃⌘S / ⌥⌘I | Toggle sidebar / inspector |
| ⌘R | Refresh |
| ⌘, | Settings |
