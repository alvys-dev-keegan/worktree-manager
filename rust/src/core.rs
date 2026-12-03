//! Worktree and chat logic. Everything returns serde_json values the UI consumes directly.
use serde_json::{json, Map, Value};
use std::collections::{HashMap, HashSet, VecDeque};
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::{Arc, Mutex, OnceLock};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

const DEP_DIRS: [&str; 6] = ["node_modules", ".next", ".turbo", ".tscache", ".angular", "dist"];
const MAX_SIZE_WORKERS: usize = 3;

fn home() -> PathBuf {
    PathBuf::from(std::env::var("HOME").unwrap_or_default())
}
fn root() -> PathBuf {
    std::env::var("GIT_ROOT").map(PathBuf::from).unwrap_or_else(|_| home().join("Documents/GitHub"))
}
fn state_dir() -> PathBuf {
    let d = home().join(".worktree-manager");
    let _ = fs::create_dir_all(&d);
    d
}
fn s(p: &Path) -> String {
    p.to_string_lossy().into_owned()
}

struct Out {
    ok: bool,
    out: String,
    err: String,
}
fn run(cmd: &str, args: &[&str], cwd: Option<&str>) -> Out {
    let mut c = Command::new(cmd);
    c.args(args);
    if let Some(d) = cwd {
        c.current_dir(d);
    }
    match c.output() {
        Ok(o) => Out {
            ok: o.status.success(),
            out: String::from_utf8_lossy(&o.stdout).trim().to_string(),
            err: String::from_utf8_lossy(&o.stderr).trim().to_string(),
        },
        Err(e) => Out { ok: false, out: String::new(), err: e.to_string() },
    }
}
fn git(cwd: &str, args: &[&str]) -> Out {
    run("git", args, Some(cwd))
}

// ---------- worktrees ----------
#[derive(Clone, Default)]
struct Wt {
    repo: String,
    path: String,
    head: String,
    branch: Option<String>,
    is_main: bool,
    detached: bool,
    prunable: bool,
}

fn discover_repos() -> Vec<String> {
    let mut v: Vec<String> = fs::read_dir(root())
        .map(|rd| {
            rd.flatten()
                .filter(|e| e.path().join(".git/HEAD").exists())
                .map(|e| s(&e.path()))
                .collect()
        })
        .unwrap_or_default();
    v.sort();
    v
}

fn list_worktrees(repo: &str) -> Vec<Wt> {
    let r = git(repo, &["worktree", "list", "--porcelain"]);
    if !r.ok {
        return vec![];
    }
    r.out
        .split("\n\n")
        .filter(|b| !b.is_empty())
        .enumerate()
        .map(|(i, blk)| {
            let mut w = Wt { repo: repo.to_string(), is_main: i == 0, ..Default::default() };
            for line in blk.lines() {
                if let Some(p) = line.strip_prefix("worktree ") {
                    w.path = p.to_string();
                } else if let Some(h) = line.strip_prefix("HEAD ") {
                    w.head = h.chars().take(7).collect();
                } else if let Some(b) = line.strip_prefix("branch ") {
                    w.branch = Some(b.trim_start_matches("refs/heads/").to_string());
                } else if line == "detached" {
                    w.detached = true;
                } else if line.starts_with("prunable") {
                    w.prunable = true;
                }
            }
            w
        })
        .collect()
}

fn all_worktrees() -> Vec<Wt> {
    let repos = discover_repos();
    std::thread::scope(|sc| {
        let hs: Vec<_> = repos.iter().map(|r| sc.spawn(move || list_worktrees(r))).collect();
        hs.into_iter().flat_map(|h| h.join().unwrap_or_default()).collect()
    })
}

// ---------- PR lookup (cached) ----------
type PrMap = HashMap<String, Value>;
static PR_CACHE: OnceLock<Mutex<HashMap<String, (Instant, PrMap, bool)>>> = OnceLock::new();
fn pr_cache() -> &'static Mutex<HashMap<String, (Instant, PrMap, bool)>> {
    PR_CACHE.get_or_init(Default::default)
}

fn pr_map(repo: &str) -> (PrMap, bool) {
    if let Some((at, m, ok)) = pr_cache().lock().unwrap().get(repo) {
        if at.elapsed() < Duration::from_secs(90) {
            return (m.clone(), *ok);
        }
    }
    let r = run(
        "gh",
        &["pr", "list", "--author", "@me", "--state", "all", "--limit", "300", "--json", "headRefName,state,number,url"],
        Some(repo),
    );
    let mut map: PrMap = HashMap::new();
    if r.ok {
        if let Ok(Value::Array(list)) = serde_json::from_str::<Value>(&r.out) {
            for p in list {
                let br = p["headRefName"].as_str().unwrap_or("").to_string();
                let open = p["state"] == "OPEN";
                let better = match map.get(&br) {
                    None => true,
                    Some(prev) => {
                        let prev_open = prev["state"] == "OPEN";
                        (open && !prev_open) || (!prev_open && p["number"].as_u64() > prev["number"].as_u64())
                    }
                };
                if better {
                    map.insert(br, p);
                }
            }
        }
    }
    pr_cache().lock().unwrap().insert(repo.to_string(), (Instant::now(), map.clone(), r.ok));
    (map, r.ok)
}

fn inspect(w: &Wt, prs: &PrMap) -> Value {
    let exists = Path::new(&w.path).exists();
    let name = Path::new(&w.path).file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
    let repo_name = Path::new(&w.repo).file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
    let mut o = json!({
        "repo": w.repo, "path": w.path, "head": w.head, "branch": w.branch, "isMain": w.is_main,
        "detached": w.detached, "prunable": w.prunable, "name": name, "repoName": repo_name, "exists": exists,
    });
    let m = o.as_object_mut().unwrap();
    if !exists || w.prunable {
        m.insert("status".into(), "prunable".into());
        m.insert("reason".into(), "Folder is gone; prune it".into());
        return o;
    }
    let (dirty, unpushed, last) = std::thread::scope(|sc| {
        let a = sc.spawn(|| git(&w.path, &["status", "--porcelain"]));
        let b = sc.spawn(|| git(&w.path, &["rev-list", "--count", "HEAD", "--not", "--remotes"]));
        let c = sc.spawn(|| git(&w.path, &["log", "-1", "--format=%ct"]));
        (a.join().unwrap(), b.join().unwrap(), c.join().unwrap())
    });
    let dirty_n = if dirty.out.is_empty() { 0 } else { dirty.out.lines().count() };
    let unpushed_n: u64 = unpushed.out.parse().unwrap_or(0);
    let pr = w.branch.as_ref().and_then(|b| prs.get(b));
    let pr_state = pr.and_then(|p| p["state"].as_str()).unwrap_or("");
    let pr_num = pr.and_then(|p| p["number"].as_u64()).unwrap_or(0);
    let (status, reason) = if w.is_main {
        ("main", "Main checkout".to_string())
    } else if dirty_n > 0 {
        ("keep", format!("{dirty_n} uncommitted change(s)"))
    } else if pr_state == "MERGED" {
        ("safe", format!("PR #{pr_num} merged"))
    } else if pr_state == "OPEN" {
        ("active", format!("PR #{pr_num} open"))
    } else if unpushed_n > 0 {
        let why = if pr.is_some() { format!(", PR #{pr_num} {}", pr_state.to_lowercase()) } else { ", no PR".into() };
        ("review", format!("{unpushed_n} commit(s) not on any remote{why}"))
    } else if pr.is_some() {
        ("safe", format!("PR #{pr_num} {}, nothing unpushed", pr_state.to_lowercase()))
    } else {
        ("review", "No PR found; everything is on a remote".to_string())
    };
    m.insert("dirty".into(), dirty_n.into());
    m.insert("unpushed".into(), unpushed_n.into());
    m.insert("pr".into(), pr.cloned().unwrap_or(Value::Null));
    let ms = last.out.parse::<u64>().ok().map(|t| t * 1000);
    m.insert("lastCommit".into(), ms.map(Value::from).unwrap_or(Value::Null));
    m.insert("status".into(), status.into());
    m.insert("reason".into(), reason.into());
    o
}

// ---------- sizes (background workers, cached on disk) ----------
#[derive(Default)]
struct Sizes {
    done: HashMap<String, (u64, u64, u64)>, // path -> (total, deps, at_secs)
    queue: VecDeque<String>,
    queued: HashSet<String>,
    running: usize,
}
static SIZES: OnceLock<Arc<Mutex<Sizes>>> = OnceLock::new();
fn sizes() -> &'static Arc<Mutex<Sizes>> {
    SIZES.get_or_init(|| {
        let mut sz = Sizes::default();
        if let Ok(t) = fs::read_to_string(state_dir().join("sizes.json")) {
            if let Ok(Value::Object(m)) = serde_json::from_str::<Value>(&t) {
                for (k, v) in m {
                    sz.done.insert(k, (v["total"].as_u64().unwrap_or(0), v["deps"].as_u64().unwrap_or(0), v["at"].as_u64().unwrap_or(0)));
                }
            }
        }
        Arc::new(Mutex::new(sz))
    })
}
fn now_secs() -> u64 {
    SystemTime::now().duration_since(UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0)
}
fn du(p: &str) -> u64 {
    run("du", &["-sk", p], None).out.split_whitespace().next().and_then(|n| n.parse::<u64>().ok()).unwrap_or(0) * 1024
}
fn save_sizes(sz: &Sizes) {
    let mut m = Map::new();
    for (k, (t, d, a)) in &sz.done {
        m.insert(k.clone(), json!({"total": t, "deps": d, "at": a}));
    }
    let _ = fs::write(state_dir().join("sizes.json"), Value::Object(m).to_string());
}
fn queue_size(p: &str, force: bool) {
    let mut sz = sizes().lock().unwrap();
    if !force {
        if let Some((_, _, at)) = sz.done.get(p) {
            if now_secs().saturating_sub(*at) < 6 * 3600 {
                return;
            }
        }
    }
    if !sz.queued.insert(p.to_string()) {
        return;
    }
    sz.queue.push_back(p.to_string());
    while sz.running < MAX_SIZE_WORKERS && sz.running < sz.queue.len() {
        sz.running += 1;
        std::thread::spawn(size_worker);
    }
}
fn size_worker() {
    loop {
        let p = {
            let mut sz = sizes().lock().unwrap();
            match sz.queue.pop_front() {
                Some(p) => p,
                None => {
                    sz.running -= 1;
                    return;
                }
            }
        };
        let total = du(&p);
        let deps: u64 = DEP_DIRS.iter().map(|d| Path::new(&p).join(d)).filter(|dp| dp.exists()).map(|dp| du(&s(&dp))).sum();
        let mut sz = sizes().lock().unwrap();
        sz.done.insert(p.clone(), (total, deps, now_secs()));
        sz.queued.remove(&p);
        save_sizes(&sz);
    }
}

// ---------- chats ----------
struct Chat {
    id: String,
    title: String,
    cwd: Option<String>,
    branch: Option<String>,
    messages: u64,
    updated: u64,
    bytes: u64,
    mentions: HashSet<String>, // directories under GIT_ROOT the transcript refers to
}
static CHATS: OnceLock<Mutex<HashMap<String, (u64, Arc<Chat>)>>> = OnceLock::new();

fn collect_mentions(text: &str, prefix: &str, out: &mut HashSet<String>) {
    const NESTED: &str = "/.claude/worktrees/";
    let mut from = 0;
    while let Some(i) = text[from..].find(prefix) {
        let start = from + i + prefix.len();
        let rest = &text[start..];
        // A worktree path only counts when followed by '/' or a closing quote.
        let end = rest.find(|c: char| matches!(c, '/' | '"' | '\\' | ' ' | '\'' | '\n' | ')' | ',' | ':' | '`'));
        if let Some(e) = end.filter(|e| *e > 0 && matches!(rest.as_bytes()[*e], b'/' | b'"')) {
            let top = format!("{prefix}{}", &rest[..e]);
            if let Some(nested) = rest[e..].strip_prefix(NESTED) {
                let n = nested.find(|c: char| !(c.is_ascii_alphanumeric() || c == '-' || c == '_')).unwrap_or(nested.len());
                if n > 0 {
                    out.insert(format!("{top}{NESTED}{}", &nested[..n]));
                }
            }
            out.insert(top);
        }
        from = start;
    }
}

fn parse_chat(file: &Path, mtime: u64, bytes: u64) -> Chat {
    let text = fs::read_to_string(file).unwrap_or_default();
    let prefix = format!("{}/", s(&root()));
    let (mut title, mut first_user, mut cwd, mut branch, mut msgs) = (None::<String>, None::<String>, None::<String>, None::<String>, 0u64);
    for line in text.lines() {
        let is_user = line.contains("\"type\":\"user\"");
        if !(is_user || line.contains("\"aiTitle\"") || cwd.is_none()) {
            continue;
        }
        let Ok(d) = serde_json::from_str::<Value>(line) else { continue };
        if let Some(t) = d["aiTitle"].as_str() {
            title = Some(t.to_string());
        }
        if cwd.is_none() {
            cwd = d["cwd"].as_str().map(String::from);
        }
        if let Some(b) = d["gitBranch"].as_str() {
            branch = Some(b.to_string());
        }
        if d["type"] == "user" && d["isMeta"] != true && d["isSidechain"] != true {
            msgs += 1;
            if first_user.is_none() {
                let c = &d["message"]["content"];
                let t = match c {
                    Value::String(x) => x.clone(),
                    Value::Array(a) => a.iter().find(|x| x["type"] == "text").and_then(|x| x["text"].as_str()).unwrap_or("").to_string(),
                    _ => String::new(),
                };
                if !t.is_empty() && !t.starts_with('<') {
                    first_user = Some(t.split_whitespace().collect::<Vec<_>>().join(" ").chars().take(120).collect());
                }
            }
        }
    }
    let mut mentions = HashSet::new();
    collect_mentions(&text, &prefix, &mut mentions);
    Chat {
        id: file.file_stem().map(|x| x.to_string_lossy().into_owned()).unwrap_or_default(),
        title: title.or(first_user).unwrap_or_else(|| "(untitled)".into()),
        cwd, branch, messages: msgs, updated: mtime, bytes, mentions,
    }
}

fn links_file() -> PathBuf {
    state_dir().join("links.json")
}
fn read_links() -> Map<String, Value> {
    fs::read_to_string(links_file()).ok().and_then(|t| serde_json::from_str::<Value>(&t).ok()).and_then(|v| v.as_object().cloned()).unwrap_or_default()
}

fn list_chats(wts: &[Wt]) -> Vec<Value> {
    let links = read_links();
    let cache = CHATS.get_or_init(Default::default);
    let mut files = vec![];
    if let Ok(dirs) = fs::read_dir(home().join(".claude/projects")) {
        for d in dirs.flatten() {
            if let Ok(fs_) = fs::read_dir(d.path()) {
                for f in fs_.flatten() {
                    let p = f.path();
                    if p.extension().is_some_and(|e| e == "jsonl") {
                        if let Ok(md) = f.metadata() {
                            let mt = md.modified().ok().and_then(|t| t.duration_since(UNIX_EPOCH).ok()).map(|d| d.as_millis() as u64).unwrap_or(0);
                            files.push((p, mt, md.len()));
                        }
                    }
                }
            }
        }
    }
    let stale: Vec<_> = files
        .iter()
        .filter(|(p, mt, _)| cache.lock().unwrap().get(&s(p)).map(|(m, _)| m != mt).unwrap_or(true))
        .collect();
    for batch in stale.chunks(8) {
        std::thread::scope(|sc| {
            let hs: Vec<_> = batch.iter().map(|(p, mt, b)| sc.spawn(move || (s(p), *mt, parse_chat(p, *mt, *b)))).collect();
            for h in hs {
                if let Ok((k, mt, c)) = h.join() {
                    cache.lock().unwrap().insert(k, (mt, Arc::new(c)));
                }
            }
        });
    }
    let mut out: Vec<(u64, Value)> = vec![];
    for (p, _, _) in &files {
        let Some((_, c)) = cache.lock().unwrap().get(&s(p)).cloned() else { continue };
        let mut linked = links.get(&c.id).and_then(|v| v.as_str()).map(String::from);
        let mut auto = false;
        if linked.is_none() {
            if let Some(w) = wts.iter().find(|w| !w.is_main && (c.cwd.as_deref() == Some(&w.path) || c.mentions.contains(&w.path))) {
                linked = Some(w.path.clone());
                auto = true;
            }
        }
        out.push((c.updated, json!({
            "id": c.id, "title": c.title, "cwd": c.cwd, "branch": c.branch, "messages": c.messages,
            "updated": c.updated, "bytes": c.bytes, "linked": linked, "auto": auto,
        })));
    }
    out.sort_by(|a, b| b.0.cmp(&a.0));
    out.into_iter().map(|(_, v)| v).collect()
}

// ---------- API ----------
pub fn state() -> Value {
    let wts = all_worktrees();
    let repos: Vec<String> = wts.iter().map(|w| w.repo.clone()).collect::<HashSet<_>>().into_iter().collect();
    let prs: HashMap<String, (PrMap, bool)> = std::thread::scope(|sc| {
        let hs: Vec<_> = repos.iter().map(|r| sc.spawn(move || (r.clone(), pr_map(r)))).collect();
        hs.into_iter().filter_map(|h| h.join().ok()).collect()
    });
    let mut items: Vec<Value> = std::thread::scope(|sc| {
        let hs: Vec<_> = wts.iter().map(|w| { let m = &prs[&w.repo].0; sc.spawn(move || inspect(w, m)) }).collect();
        hs.into_iter().filter_map(|h| h.join().ok()).collect()
    });
    for it in &items {
        if it["exists"] == true && it["status"] != "prunable" {
            queue_size(it["path"].as_str().unwrap_or(""), std::env::var_os("WTM_NOCACHE").is_some());
        }
    }
    let (done, pending) = {
        let sz = sizes().lock().unwrap();
        (sz.done.clone(), sz.queue.len() + sz.running)
    };
    for it in items.iter_mut() {
        let path = it["path"].as_str().unwrap_or("").to_string();
        it["size"] = done.get(&path).map(|(t, d, _)| json!({"total": t, "deps": d})).unwrap_or(Value::Null);
    }
    let df = run("df", &["-k", "/System/Volumes/Data"], None);
    let cols: Vec<&str> = df.out.lines().nth(1).unwrap_or("").split_whitespace().collect();
    let kb = |i: usize| cols.get(i).and_then(|x| x.parse::<u64>().ok()).unwrap_or(0) * 1024;
    let mut gh_failed: Vec<String> = prs
        .iter()
        .filter(|(_, (_, ok))| !*ok)
        .map(|(r, _)| Path::new(r).file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default())
        .collect();
    gh_failed.sort();
    json!({
        "worktrees": items, "disk": {"total": kb(1), "free": kb(3)},
        "sizing": pending, "ghOk": prs.values().all(|(_, ok)| *ok),
        "ghFailed": gh_failed,
    })
}

/// Blocks until the background size workers are idle (benchmarking only).
pub fn wait_sizes() {
    loop {
        {
            let sz = sizes().lock().unwrap();
            if sz.queue.is_empty() && sz.running == 0 {
                return;
            }
        }
        std::thread::sleep(Duration::from_millis(20));
    }
}

pub fn chats() -> Value {
    json!({ "chats": list_chats(&all_worktrees()) })
}

fn guard(p: &str) -> Result<Wt, String> {
    let w = all_worktrees().into_iter().find(|w| w.path == p).ok_or("Not a known worktree")?;
    if w.is_main {
        return Err("Refusing: main checkout".into());
    }
    Ok(w)
}
fn osa(script: &str, argv: &[&str]) {
    let mut args = vec!["-e", script];
    args.extend_from_slice(argv);
    let _ = run("osascript", &args, None);
}
fn str_arg<'a>(b: &'a Value, k: &str) -> Result<&'a str, String> {
    b[k].as_str().ok_or_else(|| format!("Missing {k}"))
}

pub fn action(name: &str, b: &Value) -> Result<Value, String> {
    let result = match name {
        "remove" => {
            let p = str_arg(b, "path")?;
            let w = guard(p)?;
            let mut args = vec!["worktree", "remove"];
            if b["force"] == true {
                args.push("--force");
            }
            args.push(p);
            let r = git(&w.repo, &args);
            if !r.ok {
                return Err(if r.err.is_empty() { "git worktree remove failed".into() } else { r.err });
            }
            if b["deleteBranch"] == true {
                if let Some(br) = &w.branch {
                    git(&w.repo, &["branch", "-D", br]);
                }
            }
            sizes().lock().unwrap().done.remove(p);
            json!({"removed": p})
        }
        "cleanDeps" => {
            let p = str_arg(b, "path")?;
            guard(p)?;
            let mut gone = vec![];
            for d in DEP_DIRS {
                let dp = Path::new(p).join(d);
                let Ok(md) = fs::symlink_metadata(&dp) else { continue };
                let r = if md.is_dir() { fs::remove_dir_all(&dp) } else { fs::remove_file(&dp) };
                r.map_err(|e| format!("{d}: {e}"))?;
                gone.push(d);
            }
            queue_size(p, true);
            json!({"cleaned": gone})
        }
        "prune" => {
            let repo = str_arg(b, "repo")?;
            if !discover_repos().iter().any(|r| r == repo) {
                return Err("Unknown repo".into());
            }
            json!({"ok": git(repo, &["worktree", "prune"]).ok})
        }
        "open" => {
            let p = str_arg(b, "path")?;
            if !Path::new(p).exists() {
                return Err("Path missing".into());
            }
            match str_arg(b, "app")? {
                "code" => drop(run("open", &["-a", "Visual Studio Code", p], None)),
                "finder" => drop(run("open", &[p], None)),
                "terminal" => osa("on run a\ntell application \"Terminal\"\nactivate\ndo script \"cd \" & quoted form of item 1 of a\nend tell\nend run", &[p]),
                _ => return Err("Unknown app".into()),
            }
            json!({"ok": true})
        }
        "openUrl" => {
            let u = str_arg(b, "url")?;
            if !u.starts_with("https://") {
                return Err("Only https links".into());
            }
            run("open", &[u], None);
            json!({"ok": true})
        }
        "newChat" => {
            let p = str_arg(b, "path")?;
            if !Path::new(p).exists() {
                return Err("Path missing".into());
            }
            osa("on run a\ntell application \"Terminal\"\nactivate\ndo script \"cd \" & quoted form of item 1 of a & \" && claude\"\nend tell\nend run", &[p]);
            json!({"ok": true})
        }
        "resumeChat" => {
            let id = str_arg(b, "id")?;
            if !id.chars().all(|c| c.is_ascii_alphanumeric() || c == '-' || c == '_') {
                return Err("Bad id".into());
            }
            let chats = list_chats(&all_worktrees());
            let chat = chats.iter().find(|c| c["id"] == id).ok_or("Chat not found")?;
            let root_s = s(&root());
            let dir = chat["cwd"].as_str().filter(|d| Path::new(d).exists()).unwrap_or(&root_s).to_string();
            osa("on run a\ntell application \"Terminal\"\nactivate\ndo script \"cd \" & quoted form of item 1 of a & \" && claude --resume \" & item 2 of a\nend tell\nend run", &[&dir, id]);
            json!({"ok": true})
        }
        "linkChat" => {
            let id = str_arg(b, "id")?;
            if id.is_empty() || !id.chars().all(|c| c.is_ascii_alphanumeric() || c == '-' || c == '_') {
                return Err("Bad id".into());
            }
            let mut links = read_links();
            match b["path"].as_str().filter(|p| !p.is_empty()) {
                Some(p) => links.insert(id.to_string(), p.into()),
                None => links.remove(id),
            };
            fs::write(links_file(), serde_json::to_string_pretty(&Value::Object(links)).unwrap_or_default()).map_err(|e| e.to_string())?;
            json!({"ok": true})
        }
        _ => return Err("unknown action".into()),
    };
    pr_cache().lock().unwrap().clear();
    Ok(result)
}
