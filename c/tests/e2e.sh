#!/bin/bash
# End-to-end test: runs the real binary against a throwaway repo under a fake HOME, so it never touches your
# own worktrees, chats or ~/.worktree-manager. Usage: c/tests/e2e.sh [path/to/worktree-manager]
set -uo pipefail
BIN="$(cd "$(dirname "${1:-$(dirname "$0")/../build/worktree-manager}")" && pwd)/$(basename "${1:-worktree-manager}")"
T="$(cd "$(mktemp -d)" && pwd -P)"
trap '[ -n "$T" ] && [ -d "$T" ] && rm -rf "$T"' EXIT
PASS=0 FAIL=0

check() { # check "description" <exit-code>
  if [ "$2" = 0 ]; then PASS=$((PASS+1)); echo "  ok   $1"; else FAIL=$((FAIL+1)); echo "  FAIL $1"; fi
}
py() { python3 -c "import json,sys; d=json.loads(sys.stdin.readline()); $1"; } # evaluates against first JSON line
unset GIT_ROOT WTM_EDITOR
run() { HOME="$T/home" "$@"; }
act() { run "$BIN" --action "$@" || true; } # the CLI exits 1 on an error reply; the reply text is what we check

export GIT_AUTHOR_NAME=t GIT_AUTHOR_EMAIL=t@t GIT_COMMITTER_NAME=t GIT_COMMITTER_EMAIL=t@t
mkdir -p "$T/home" "$T/code/app"
git -C "$T/code/app" init -q -b main && git -C "$T/code/app" commit -q --allow-empty -m init
git -C "$T/code/app" worktree add -q -b feat "$T/code/app-feat"
WT="$T/code/app-feat"

echo "auto-detect: ~/code exists and no config"
mv "$T/code" "$T/home/code"; WT="$T/home/code/app-feat"
git -C "$T/home/code/app" worktree repair "$WT" 2>/dev/null
OUT=$(run "$BIN" --state-only | head -1)
echo "$OUT" | py "assert [w['name'] for w in d['worktrees']] == ['app','app-feat'], d['worktrees']"; check "finds the repo and its worktree" $?
echo "$OUT" | py "assert d['config']['roots'] == ['$T/home/code'], d['config']"; check "reports the root it scanned" $?
echo "$OUT" | py "w={x['name']:x for x in d['worktrees']}; assert w['app']['status']=='main' and w['app-feat']['status']=='review', w"; check "classifies main and unpushed worktrees" $?

echo "config.json"
mkdir -p "$T/home/.worktree-manager"
printf '{"roots":["~/elsewhere"],"editor":"Zed","depDirs":["keepout","../escape","a/b"]}' > "$T/home/.worktree-manager/config.json"
OUT=$(run "$BIN" --state-only | head -1)
echo "$OUT" | py "assert d['config']['roots']==['$T/home/elsewhere'] and d['config']['editor']=='Zed' and d['worktrees']==[], d['config']"; check "roots and editor come from config.json" $?
mkdir -p "$T/home/elsewhere" && mv "$T/home/code/app" "$T/home/elsewhere/app" && mv "$WT" "$T/home/elsewhere/app-feat" && WT="$T/home/elsewhere/app-feat"
git -C "$T/home/elsewhere/app" worktree repair "$WT" 2>/dev/null
OUT=$(run "$BIN" --state-only | head -1)
echo "$OUT" | py "assert len(d['worktrees'])==2, d['worktrees']"; check "a configured root is scanned" $?
OUT=$(GIT_ROOT="$T/nowhere" run "$BIN" --state-only | head -1)
echo "$OUT" | py "assert d['config']['roots']==['$T/nowhere'] and d['worktrees']==[]"; check "GIT_ROOT overrides the config file" $?
printf '[1,2' > "$T/home/.worktree-manager/config.json"
OUT=$(run "$BIN" --state-only | head -1)
echo "$OUT" | py "assert d['config']['error'], d['config']"; check "a broken config.json is reported, not fatal" $?

echo "Free dependencies"
printf '{"roots":["~/elsewhere"],"depDirs":["keepout","../escape","a/b"]}' > "$T/home/.worktree-manager/config.json"
mkdir -p "$WT/keepout" "$WT/node_modules" && touch "$WT/keepout/f" "$WT/node_modules/f"
mkdir -p "$T/home/elsewhere/escape" && touch "$T/home/elsewhere/escape/precious"
act cleanDeps "{\"path\":\"$WT\"}" >/dev/null
[ ! -e "$WT/keepout" ] && [ -e "$WT/node_modules" ]; check "removes only the configured folders" $?
[ -e "$T/home/elsewhere/escape/precious" ]; check "ignores depDirs entries that are paths" $?
act cleanDeps "{\"path\":\"$T/home/elsewhere/app\"}" | grep -q "Refusing: main checkout"; check "refuses the main checkout" $?

echo "Settings"
mkdir -p "$T/home/other-root"
act saveConfig "{\"roots\":[\"~/other-root\"],\"editor\":\"Cursor\",\"depDirs\":[\"build\"],\"claudeCommand\":\"claude --foo\"}" | grep -q '^200'; check "saveConfig accepts a valid config" $?
OUT=$(run "$BIN" --config)
echo "$OUT" | py "assert d['roots'][0]['path']=='$T/home/other-root' and d['roots'][0]['exists'] and d['editor']=='Cursor' and d['depDirs']==['build'] and d['claudeCommand']=='claude --foo', d"; check "saved settings are read back" $?
act saveConfig '{"roots":["~/does-not-exist"],"editor":"Cursor","depDirs":["build"],"claudeCommand":"claude"}' | grep -qi 'not a folder\|exist\|folder'; check "saveConfig rejects a missing folder" $?
act saveConfig "{\"roots\":[\"~/other-root\"],\"editor\":\"Cursor\",\"depDirs\":[\"../x\"],\"claudeCommand\":\"claude\"}" | grep -q 'not a folder name'; check "saveConfig rejects path-like dependency names" $?
act saveConfig "{\"roots\":[\"~/other-root\"],\"editor\":\"\",\"depDirs\":[\"build\"],\"claudeCommand\":\"claude\"}" | grep -q "can't be empty"; check "saveConfig rejects an empty editor" $?
OUT=$(run "$BIN" --config); echo "$OUT" | py "assert d['editor']=='Cursor' and d['depDirs']==['build'], d"; check "a rejected save leaves the config unchanged" $?
act saveConfig "{\"roots\":[],\"editor\":\"Visual Studio Code\",\"depDirs\":[\"node_modules\",\".next\",\".turbo\",\".tscache\",\".angular\",\"dist\"],\"claudeCommand\":\"claude\"}" | grep -q '^200'; check "saving defaults succeeds" $?
grep -q '"editor"\|depDirs' "$T/home/.worktree-manager/config.json"; [ $? -ne 0 ]; check "defaults are omitted from config.json" $?
rm -rf "$T/home/other-root"; printf '{"roots":["~/elsewhere"]}' > "$T/home/.worktree-manager/config.json"

echo "Chats"
mkdir -p "$T/home/.claude/projects/p"
{
  printf '{"type":"user","cwd":"%s","gitBranch":"feat","message":{"role":"user","content":"Fix the   login\\nbug"}}\n' "$WT"
  printf '{"type":"assistant","message":{"role":"assistant","content":[{"type":"text","text":"ok"}]}}\n'
  printf '{"type":"user","isMeta":true,"message":{"role":"user","content":"meta"}}\n'
  printf '{"type":"user","message":{"role":"user","content":[{"type":"text","text":"thanks"}]}}\n'
} > "$T/home/.claude/projects/p/abc-123.jsonl"
OUT=$(run "$BIN" --chats-only | head -1)
echo "$OUT" | py "c=d['chats'][0]; assert c['id']=='abc-123' and c['title']=='Fix the login bug' and c['messages']==2 and c['linked']=='$WT' and c['auto'], c"; check "parses a transcript and links it to its worktree" $?

echo "Actions"
act openUrl '{"url":"http://example.com"}' | grep -q "Only https"; check "refuses non-https links" $?
act remove '{"path":"/tmp"}' | grep -q "Not a known worktree"; check "refuses paths that are not worktrees" $?
act open '{"path":"/tmp","app":"finder"}' | grep -q "Not a known worktree"; check "open refuses paths that are not worktrees" $?
act newChat '{"path":"/tmp"}' | grep -q "Not a known worktree"; check "newChat refuses paths that are not worktrees" $?
act linkChat '{"id":"../x","path":"/tmp"}' | grep -q "Bad id"; check "rejects malformed chat ids" $?
act remove "{\"path\":\"$WT\"}" | grep -q "untracked files"; check "git's refusal to drop untracked files is passed through" $?
rm -rf "$WT/node_modules"
act remove "{\"path\":\"$WT\",\"deleteBranch\":true}" | grep -q '"removed"'; check "removes a worktree" $?
[ ! -e "$WT" ] && [ -z "$(git -C "$T/home/elsewhere/app" branch --list feat)" ]; check "...and its branch" $?

echo; echo "$PASS passed, $FAIL failed"
[ "$FAIL" = 0 ]
