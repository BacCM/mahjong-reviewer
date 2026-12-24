use convlog::tenhou::Log as TenhouLog;
use convlog::Event as LogEvent;
use serde_json::{json, Value};
use sha2::{Digest, Sha256};
use std::collections::{BTreeMap, HashMap, HashSet, VecDeque};
use std::env;
use std::fs;
use std::io::{BufRead, BufReader, Write};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

const KEY_VERSION: &str = "mr-batch-v1";

fn now_secs() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_secs())
        .unwrap_or(0)
}

fn exe_dir() -> PathBuf {
    env::current_exe()
        .ok()
        .and_then(|p| p.parent().map(|p| p.to_path_buf()))
        .unwrap_or_else(|| PathBuf::from("."))
}

fn first_existing(cands: Vec<PathBuf>) -> Option<PathBuf> {
    cands.into_iter().find(|p| p.is_file())
}

fn find_tool(env_name: &str, name: &str) -> Option<PathBuf> {
    if let Ok(v) = env::var(env_name) {
        let p = PathBuf::from(v);
        if p.is_file() {
            return Some(p);
        }
    }
    let d = exe_dir();
    let mut c = Vec::new();
    for base in [
        d.clone(),
        d.join(".."),
        d.join("../.."),
        d.join("../../.."),
        d.join("../../../.."),
    ] {
        c.push(base.join(format!("{name}.exe")));
        c.push(base.join(format!("{name}")));
        c.push(base.join("third_party/mjai-reviewer/target/release").join(format!("{name}.exe")));
        c.push(base.join("tools/mr-import/target/release").join(format!("{name}.exe")));
        c.push(base.join("tools/mr-batch/target/release").join(format!("{name}.exe")));
    }
    c.push(PathBuf::from(format!(
        "D:/fun_files/mahjong/application/third_party/mjai-reviewer/target/release/{name}.exe"
    )));
    c.push(PathBuf::from(format!(
        "D:/fun_files/mahjong/application/tools/mr-import/target/release/{name}.exe"
    )));
    first_existing(c)
}

fn find_reviewer(cli: Option<&str>) -> Option<PathBuf> {
    if let Some(p) = cli {
        let p = PathBuf::from(p);
        if p.is_file() {
            return Some(p);
        }
    }
    find_tool("MR_REVIEWER", "mjai-reviewer")
}

fn find_mr_import(cli: Option<&str>) -> Option<PathBuf> {
    if let Some(p) = cli {
        let p = PathBuf::from(p);
        if p.is_file() {
            return Some(p);
        }
    }
    find_tool("MR_IMPORT", "mr-import")
}

fn find_akochan(cli: Option<&str>) -> Option<PathBuf> {
    let mut cands = Vec::new();
    if let Some(p) = cli {
        cands.push(PathBuf::from(p));
    }
    if let Ok(v) = env::var("MR_AKOCHAN") {
        cands.push(PathBuf::from(v));
    }
    let d = exe_dir();
    for base in [d.clone(), d.join(".."), d.join("../.."), d.join("../../..")] {
        cands.push(base.join("akochan"));
        cands.push(base.join("third_party/akochan"));
    }
    cands.push(PathBuf::from("D:/fun_files/mahjong/application/third_party/akochan"));
    cands.into_iter().find(|p| p.join("system.exe").is_file() || p.join("system").is_file())
}

fn find_tactics(cli: Option<&str>) -> Option<PathBuf> {
    let mut cands = Vec::new();
    if let Some(p) = cli {
        cands.push(PathBuf::from(p));
    }
    if let Ok(v) = env::var("MR_TACTICS") {
        cands.push(PathBuf::from(v));
    }
    let d = exe_dir();
    for base in [d.clone(), d.join(".."), d.join("../.."), d.join("../../..")] {
        cands.push(base.join("tactics.json"));
        cands.push(base.join("third_party/mjai-reviewer/tactics.json"));
    }
    cands.push(PathBuf::from("D:/fun_files/mahjong/application/third_party/mjai-reviewer/tactics.json"));
    cands.into_iter().find(|p| p.is_file())
}

fn env_nonempty(name: &str) -> Option<String> {
    env::var(name).ok().filter(|v| !v.trim().is_empty())
}

fn home_root() -> PathBuf {
    if let Some(v) = env_nonempty("MR_HOME") {
        return PathBuf::from(v);
    }
    if let Some(v) = env_nonempty("USERPROFILE") {
        return PathBuf::from(v).join("mahjong-reviewer");
    }
    if let Some(v) = env_nonempty("HOME") {
        return PathBuf::from(v).join("mahjong-reviewer");
    }
    PathBuf::from("mahjong-reviewer")
}

fn copy_missing_dir(src: &Path, dst: &Path) {
    let Ok(rd) = fs::read_dir(src) else { return };
    for entry in rd.flatten() {
        let p = entry.path();
        let name = entry.file_name();
        if name == "locks" || name == "tmp" || name == "cache" {
            continue;
        }
        let target = dst.join(&name);
        if p.is_dir() {
            if fs::create_dir_all(&target).is_ok() {
                copy_missing_dir(&p, &target);
            }
        } else if p.is_file() && !target.exists() {
            if let Some(parent) = target.parent() {
                let _ = fs::create_dir_all(parent);
            }
            let _ = fs::copy(&p, &target);
        }
    }
}

pub fn migrate_legacy_home() {
    let new = home_root();
    let _ = fs::create_dir_all(&new);
    #[cfg(windows)]
    let olds: Vec<PathBuf> = env_nonempty("LOCALAPPDATA")
        .map(|v| vec![PathBuf::from(v).join("mahjong-reviewer")])
        .unwrap_or_default();
    #[cfg(not(windows))]
    let olds: Vec<PathBuf> = env_nonempty("HOME")
        .map(|v| vec![PathBuf::from(&v).join(".local/share/mahjong-reviewer")])
        .unwrap_or_default();
    for old in olds {
        if old == new || !old.is_dir() {
            continue;
        }
        copy_missing_dir(&old, &new);
        #[cfg(not(windows))]
        {
            if let Some(h) = env_nonempty("HOME") {
                let old_cfg = PathBuf::from(&h).join(".config/mahjong-reviewer/settings.ini");
                let new_cfg = new.join("settings.ini");
                if old_cfg.is_file() && !new_cfg.exists() {
                    let _ = fs::copy(&old_cfg, &new_cfg);
                }
            }
        }
    }
}

fn library_dir(cli: Option<&str>) -> PathBuf {
    if let Some(p) = cli {
        return PathBuf::from(p);
    }
    if let Ok(v) = env::var("MR_LIBRARY") {
        return PathBuf::from(v);
    }
    home_root().join("library")
}

fn read_json(path: &Path) -> Result<Value, String> {
    let text = fs::read_to_string(path).map_err(|e| format!("{}: {e}", path.display()))?;
    serde_json::from_str(&text).map_err(|e| format!("{}: {e}", path.display()))
}

fn file_kind(path: &Path) -> &'static str {
    let ext = path
        .extension()
        .and_then(|e| e.to_str())
        .unwrap_or("")
        .to_ascii_lowercase();
    match ext.as_str() {
        "html" | "htm" => "html",
        "jsonl" | "mjai" => "mjai",
        "json" => "json",
        _ => "unknown",
    }
}

fn collect_paths(inputs: &[String]) -> Vec<PathBuf> {
    let mut out = Vec::new();
    for input in inputs {
        let p = PathBuf::from(input);
        if p.is_dir() {
            collect_dir(&p, &mut out);
        } else if p.is_file() {
            out.push(p);
        }
    }
    out.sort();
    out.dedup();
    out
}

fn collect_dir(dir: &Path, out: &mut Vec<PathBuf>) {
    let Ok(rd) = fs::read_dir(dir) else { return };
    for entry in rd.flatten() {
        let p = entry.path();
        if p.is_dir() {
            collect_dir(&p, out);
        } else if matches!(
            p.extension().and_then(|e| e.to_str()).map(|e| e.to_ascii_lowercase()).as_deref(),
            Some("json") | Some("jsonl") | Some("html") | Some("htm")
        ) {
            out.push(p);
        }
    }
}

#[derive(Clone)]
struct Source {
    log_path: PathBuf,
    names: Vec<String>,
    player_hint: Option<u8>,
    source_kind: String,
    display_path: PathBuf,
}

struct Task {
    path: PathBuf,
    source: Source,
    player: u8,
    key: String,
    name: String,
    kyoku_count: usize,
    aliases: Vec<PathBuf>,
}

#[derive(Default)]
struct Counters {
    done: usize,
    cached: usize,
    errors: usize,
    needs: usize,
    active: usize,
}

struct Ctx {
    lib: PathBuf,
    reviewer: PathBuf,
    akochan: PathBuf,
    tactics: PathBuf,
    filter: String,
    threads: u32,
    json_mode: bool,
    force: bool,
    total: usize,
    counters: Arc<Mutex<Counters>>,
}

struct LockGuard {
    path: PathBuf,
}

impl Drop for LockGuard {
    fn drop(&mut self) {
        let _ = fs::remove_file(&self.path);
    }
}

struct ActiveGuard(Arc<Mutex<Counters>>);

impl Drop for ActiveGuard {
    fn drop(&mut self) {
        if let Ok(mut c) = self.0.lock() {
            c.active = c.active.saturating_sub(1);
        }
    }
}

fn run_capture(exe: &Path, args: &[&str]) -> Result<(String, String), String> {
    let out = Command::new(exe)
        .args(args)
        .output()
        .map_err(|e| format!("{}: {e}", exe.display()))?;
    if !out.status.success() {
        let err = String::from_utf8_lossy(&out.stderr).trim().to_string();
        return Err(if err.is_empty() {
            format!("{} завершился с ошибкой", exe.display())
        } else {
            err
        });
    }
    Ok((
        String::from_utf8_lossy(&out.stdout).to_string(),
        String::from_utf8_lossy(&out.stderr).to_string(),
    ))
}

fn content_hash(path: &Path) -> Result<String, String> {
    let bytes = fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let mut h = Sha256::new();
    h.update(bytes);
    Ok(format!("{:x}", h.finalize()))
}

fn prepare_source(
    path: &Path,
    import_tool: Option<&Path>,
    lib: &Path,
) -> Result<Source, String> {
    let kind = file_kind(path);
    if kind == "html" {
        let tool = import_tool.ok_or("mr-import не найден для HTML")?;
        let info_text = run_capture(tool, &["info", &path.to_string_lossy()])?.0;
        let info: Value = serde_json::from_str(info_text.trim())
            .map_err(|e| format!("mr-import info: {e}"))?;
        if info.get("kind").and_then(|v| v.as_str()) != Some("html") {
            return Err("не HTML-отчёт".into());
        }
        if info.get("frames").and_then(|v| v.as_u64()).unwrap_or(0) == 0 {
            return Err("в HTML нет встроенного лога tenhou.net/5".into());
        }
        let logs_dir = lib.join("logs");
        fs::create_dir_all(&logs_dir).map_err(|e| e.to_string())?;
        let hash = content_hash(path)?;
        let converted = logs_dir.join(format!("html-{hash}.tenhou.json"));
        let mut log = if converted.is_file() {
            match read_json(&converted) {
                Ok(v) if v.get("log").is_some() => v,
                _ => {
                    let _ = fs::remove_file(&converted);
                    Value::Null
                }
            }
        } else {
            Value::Null
        };
        if log.is_null() {
            let tmp = tmp_path(&converted);
            let res = run_capture(
                tool,
                &[
                    "from-html",
                    &path.to_string_lossy(),
                    "-o",
                    &tmp.to_string_lossy(),
                ],
            );
            if let Err(e) = res {
                let _ = fs::remove_file(&tmp);
                return Err(e);
            }
            #[cfg(windows)]
            {
                let _ = fs::remove_file(&converted);
            }
            if let Err(e) = fs::rename(&tmp, &converted) {
                let _ = fs::remove_file(&tmp);
                return Err(format!("{}: {e}", converted.display()));
            }
            log = read_json(&converted)?;
        }
        let names = names_of(&log);
        let player_hint = info
            .get("player_id")
            .and_then(|v| v.as_u64())
            .map(|v| v as u8);
        return Ok(Source {
            log_path: converted,
            names,
            player_hint,
            source_kind: "html".into(),
            display_path: path.to_path_buf(),
        });
    }
    if kind == "mjai" {
        let tool = import_tool.ok_or("mr-import не найден для MJAI")?;
        let info_text = run_capture(tool, &["info", &path.to_string_lossy()])?.0;
        let info: Value = serde_json::from_str(info_text.trim())
            .map_err(|e| format!("mr-import info: {e}"))?;
        let paired = info
            .get("paired_tenhou")
            .and_then(|v| v.as_str())
            .ok_or("рядом нет парного tenhou.json")?;
        let log = read_json(Path::new(paired))?;
        return Ok(Source {
            log_path: PathBuf::from(paired),
            names: names_of(&log),
            player_hint: None,
            source_kind: "mjai".into(),
            display_path: path.to_path_buf(),
        });
    }
    let log = read_json(path)?;
    if log.get("review").is_some() {
        return Err("это готовый отчёт, а не лог".into());
    }
    if log.get("log").is_none() {
        return Err("не tenhou.net/6 JSON".into());
    }
    Ok(Source {
        log_path: path.to_path_buf(),
        names: names_of(&log),
        player_hint: None,
        source_kind: "tenhou".into(),
        display_path: path.to_path_buf(),
    })
}

fn kyoku_count(log: &Value) -> usize {
    log.get("log")
        .and_then(|v| v.as_array())
        .map(|arr| arr.len())
        .unwrap_or(0)
}

fn final_scores_from_sc(log: &Value) -> Option<Vec<i64>> {
    let arr = log.get("sc")?.as_array()?;
    let mut scores = Vec::new();
    let mut i = 0;
    while i < arr.len() {
        let s = arr[i]
            .as_i64()
            .or_else(|| arr[i].as_f64().map(|v| v.round() as i64))?;
        scores.push(s);
        i += 2;
    }
    if scores.len() >= 2 { Some(scores) } else { None }
}

fn final_scores(log: &Value) -> Option<Vec<i64>> {
    if let Some(scores) = final_scores_from_sc(log) {
        return Some(scores);
    }
    let kyokus = log.get("log")?.as_array()?;
    let last = kyokus.last()?.as_array()?;
    let start = last.get(1)?.as_array()?;
    let result = last.last()?.as_array()?;
    let deltas = result.get(1).and_then(|v| v.as_array());
    let mut scores = Vec::with_capacity(start.len());
    for (i, v) in start.iter().enumerate() {
        let s = v.as_i64()?;
        let d = deltas
            .and_then(|a| a.get(i))
            .and_then(|x| x.as_i64())
            .unwrap_or(0);
        scores.push(s + d);
    }
    if scores.len() >= 2 { Some(scores) } else { None }
}

fn final_place(log: &Value, player: u8) -> Option<usize> {
    let scores = final_scores(log)?;
    let p = player as usize;
    if p >= scores.len() {
        return None;
    }
    let mine = scores[p];
    let mut place = 1usize;
    for (i, &s) in scores.iter().enumerate() {
        if i == p {
            continue;
        }
        if s > mine || (s == mine && i < p) {
            place += 1;
        }
    }
    Some(place)
}

fn resolve_game_log_path(v: &Value, logs_dir: &Path) -> PathBuf {
    let source_log = v["source"]["log"].as_str().unwrap_or("");
    let mut log_path = PathBuf::from(source_log);
    if let Some(fname) = log_path.file_name() {
        let cand = logs_dir.join(fname);
        if cand.is_file() {
            log_path = cand;
        }
    }
    log_path
}

fn game_place(v: &Value, logs_dir: &Path) -> Value {
    let Some(player) = v["player"]["id"].as_u64() else {
        return Value::Null;
    };
    let log_path = resolve_game_log_path(v, logs_dir);
    match read_json(&log_path) {
        Ok(log) => match final_place(&log, player as u8) {
            Some(p) => json!(p),
            None => Value::Null,
        },
        Err(_) => Value::Null,
    }
}

#[derive(Default)]
struct OverviewStats {
    games_parsed: i64,
    hands: i64,
    hand_wins: i64,
    hand_dealins: i64,
    hand_draws: i64,
    hand_other_wins: i64,
    wins_tsumo: i64,
    wins_ron: i64,
    wins_riichi: i64,
    wins_damaten: i64,
    wins_open: i64,
    deals_riichi: i64,
    deals_damaten: i64,
    deals_open: i64,
    riichi_hands: i64,
    call_hands: i64,
}

#[derive(Clone)]
struct OverviewHand {
    active: bool,
    riichi: [bool; 4],
    open: [bool; 4],
    horas: Vec<(u8, u8)>,
    draw: bool,
}

impl Default for OverviewHand {
    fn default() -> Self {
        Self {
            active: false,
            riichi: [false; 4],
            open: [false; 4],
            horas: Vec::new(),
            draw: false,
        }
    }
}

fn finish_overview_hand(st: &OverviewHand, p: usize, ov: &mut OverviewStats) {
    if !st.active {
        return;
    }
    ov.hands += 1;
    if st.riichi[p] {
        ov.riichi_hands += 1;
    }
    if st.open[p] {
        ov.call_hands += 1;
    }
    if let Some(&(actor, target)) =
        st.horas.iter().find(|&&(actor, _)| actor as usize == p)
    {
        ov.hand_wins += 1;
        if actor == target {
            ov.wins_tsumo += 1;
        } else {
            ov.wins_ron += 1;
        }
        if st.riichi[p] {
            ov.wins_riichi += 1;
        } else if st.open[p] {
            ov.wins_open += 1;
        } else {
            ov.wins_damaten += 1;
        }
        return;
    }
    let winners: Vec<u8> = st
        .horas
        .iter()
        .filter(|&&(actor, target)| actor as usize != p && target as usize == p)
        .map(|&(actor, _)| actor)
        .collect();
    if !winners.is_empty() {
        ov.hand_dealins += 1;
        let any_riichi = winners.iter().any(|&a| st.riichi[a as usize]);
        let any_open = winners.iter().any(|&a| st.open[a as usize]);
        if any_riichi {
            ov.deals_riichi += 1;
        } else if any_open {
            ov.deals_open += 1;
        } else {
            ov.deals_damaten += 1;
        }
    } else if !st.horas.is_empty() {
        ov.hand_other_wins += 1;
    } else if st.draw {
        ov.hand_draws += 1;
    }
}

fn overview_for_log(log_text: &str, player: u8, ov: &mut OverviewStats) {
    let Ok(log) = TenhouLog::from_json_str(log_text) else {
        return;
    };
    let Ok(events) = convlog::tenhou_to_mjai(&log) else {
        return;
    };
    if !events
        .iter()
        .any(|e| matches!(e, LogEvent::StartKyoku { .. }))
    {
        return;
    }
    let p = player as usize;
    if p >= 4 {
        return;
    }
    ov.games_parsed += 1;
    let mut st = OverviewHand::default();
    for ev in &events {
        match ev {
            LogEvent::StartKyoku { .. } => {
                finish_overview_hand(&st, p, ov);
                st = OverviewHand { active: true, ..OverviewHand::default() };
            }
            LogEvent::ReachAccepted { actor } => {
                let a = *actor as usize;
                if a < 4 {
                    st.riichi[a] = true;
                }
            }
            LogEvent::Chi { actor, .. }
            | LogEvent::Pon { actor, .. }
            | LogEvent::Daiminkan { actor, .. }
            | LogEvent::Kakan { actor, .. } => {
                let a = *actor as usize;
                if a < 4 {
                    st.open[a] = true;
                }
            }
            LogEvent::Hora { actor, target, .. } => {
                st.horas.push((*actor, *target));
            }
            LogEvent::Ryukyoku { .. } => {
                st.draw = true;
            }
            LogEvent::EndKyoku => {
                finish_overview_hand(&st, p, ov);
                st.active = false;
            }
            _ => {}
        }
    }
    finish_overview_hand(&st, p, ov);
}

fn names_of(log: &Value) -> Vec<String> {    log.get("name")
        .and_then(|v| v.as_array())
        .map(|a| {
            a.iter()
                .filter_map(|x| x.as_str().map(|s| s.to_string()))
                .collect()
        })
        .unwrap_or_default()
}

fn match_player(names: &[String], nick: &str) -> Option<u8> {
    let nick = nick.trim();
    if nick.is_empty() {
        return None;
    }
    names
        .iter()
        .position(|n| n.trim().to_lowercase() == nick.to_lowercase())
        .map(|i| i as u8)
}

fn log_value(path: &Path) -> Result<Value, String> {
    read_json(path)
}

fn cache_key(log: &Value, player: u8, filter: &str, tactics: Option<&Path>) -> String {
    let mut h = Sha256::new();
    h.update(KEY_VERSION.as_bytes());
    h.update(serde_json::to_vec(log).unwrap_or_default());
    h.update([player]);
    h.update(filter.as_bytes());
    if let Some(t) = tactics {
        if let Ok(bytes) = fs::read(t) {
            h.update(bytes);
        }
    }
    format!("{:x}", h.finalize())
}

fn extract_metrics(report: &Value, player: u8, name: &str, source: &Source, filter: &str) -> Value {
    let review = report.get("review").cloned().unwrap_or(Value::Null);
    let engine = report.get("engine").and_then(|v| v.as_str()).unwrap_or("akochan");
    let version = report.get("version").and_then(|v| v.as_str()).unwrap_or("");
    let rating = review.get("rating").and_then(|v| v.as_f64()).unwrap_or(0.0);
    let rating100 = if rating <= 1.5 { rating * 100.0 } else { rating };
    let mut total = 0i64;
    let mut agree = 0i64;
    let mut tolerable = 0i64;
    let mut disagree = 0i64;
    let mut ev_loss_total = 0.0f64;
    let mut risk_sum = 0.0f64;
    let mut kyokus_out = Vec::new();
    let mut decisions = Vec::new();
    let mut by_kyoku: BTreeMap<i64, (i64, i64, i64, f64)> = BTreeMap::new();
    let mut by_junme: BTreeMap<i64, (i64, i64, i64, f64)> = BTreeMap::new();

    if let Some(kyokus) = review.get("kyokus").and_then(|v| v.as_array()) {
        for k in kyokus {
            let kyoku = k.get("kyoku").and_then(|v| v.as_i64()).unwrap_or(0);
            let honba = k.get("honba").and_then(|v| v.as_i64()).unwrap_or(0);
            let mut k_total = 0i64;
            let mut k_agree = 0i64;
            let mut k_tol = 0i64;
            let mut k_dis = 0i64;
            let mut k_loss = 0.0f64;
            for e in k.get("entries").and_then(|v| v.as_array()).cloned().unwrap_or_default() {
                let acc = e.get("acceptance").and_then(|v| v.as_str()).unwrap_or("");
                let junme = e.get("junme").and_then(|v| v.as_i64()).unwrap_or(0);
                let tiles_left = e.get("tiles_left").and_then(|v| v.as_i64()).unwrap_or(0);
                let actual = first_move(e.get("actual"));
                let expected = first_move(e.get("expected"));
                let (best_ev, actual_ev, risk) = ev_stats(&e, &actual);
                let loss = (best_ev - actual_ev).max(0.0);
                total += 1;
                k_total += 1;
                match acc {
                    "agree" => {
                        agree += 1;
                        k_agree += 1;
                    }
                    "tolerable" => {
                        tolerable += 1;
                        k_tol += 1;
                    }
                    "disagree" => {
                        disagree += 1;
                        k_dis += 1;
                    }
                    _ => {}
                }
                ev_loss_total += loss;
                k_loss += loss;
                risk_sum += risk;
                let entry = by_kyoku.entry(kyoku).or_insert((0, 0, 0, 0.0));
                entry.0 += 1;
                if acc == "agree" {
                    entry.1 += 1;
                } else if acc == "disagree" {
                    entry.2 += 1;
                }
                entry.3 += loss;
                let e2 = by_junme.entry(junme).or_insert((0, 0, 0, 0.0));
                e2.0 += 1;
                if acc == "agree" {
                    e2.1 += 1;
                } else if acc == "disagree" {
                    e2.2 += 1;
                }
                e2.3 += loss;
                decisions.push(json!({
                    "kyoku": kyoku,
                    "honba": honba,
                    "junme": junme,
                    "tiles_left": tiles_left,
                    "seat": player,
                    "move_type": actual.0,
                    "actual": actual.1,
                    "expected": expected.1,
                    "acceptance": acc,
                    "risk": round2(risk),
                    "best_ev": round3(best_ev),
                    "actual_ev": round3(actual_ev),
                    "ev_loss": round3(loss),
                }));
            }
            kyokus_out.push(json!({
                "kyoku": kyoku, "honba": honba, "entries": k_total,
                "agree": k_agree, "tolerable": k_tol, "disagree": k_dis,
                "ev_loss": round3(k_loss),
            }));
        }
    }

    let match_pct = if total > 0 { agree as f64 * 100.0 / total as f64 } else { 0.0 };
    let rule = log_rule(&source.log_path);
    let played_at = log_date(&source.log_path);
    let by_kyoku_json: Vec<Value> = by_kyoku
        .into_iter()
        .map(|(k, (t, a, d, l))| json!({"kyoku": k, "entries": t, "agree": a, "disagree": d, "ev_loss": round3(l)}))
        .collect();
    let by_junme_json: Vec<Value> = by_junme
        .into_iter()
        .map(|(j, (t, a, d, l))| json!({"junme": j, "entries": t, "agree": a, "disagree": d, "ev_loss": round3(l)}))
        .collect();

    json!({
        "schema": 1,
        "cache_key": Value::Null,
        "imported_at": now_secs(),
        "played_at": played_at,
        "rule": rule,
        "source": {
            "kind": source.source_kind,
            "path": source.display_path.to_string_lossy(),
            "log": source.log_path.to_string_lossy(),
        },
        "engine": {"name": engine, "version": version},
        "player": {"id": player, "name": name},
        "partial": {"is_partial": !filter.is_empty(), "filter": filter},
        "summary": {
            "rating": round3(rating100),
            "match_pct": round3(match_pct),
            "total": total,
            "agree": agree,
            "tolerable": tolerable,
            "disagree": disagree,
            "ev_loss_total": round3(ev_loss_total),
            "ev_loss_avg": round3(if total > 0 { ev_loss_total / total as f64 } else { 0.0 }),
            "risk_avg": round3(if total > 0 { risk_sum / total as f64 } else { 0.0 }),
        },
        "kyokus": kyokus_out,
        "by_kyoku": by_kyoku_json,
        "by_junme": by_junme_json,
        "decisions": decisions,
    })
}

fn first_move(v: Option<&Value>) -> (String, String) {
    let m = v
        .and_then(|a| a.as_array())
        .and_then(|a| a.first())
        .cloned()
        .unwrap_or(Value::Null);
    (
        m.get("type").and_then(|x| x.as_str()).unwrap_or("").to_string(),
        m.get("pai").and_then(|x| x.as_str()).unwrap_or("").to_string(),
    )
}

fn same_move(a: &(String, String), b: &(String, String)) -> bool {
    a.0 == b.0 && a.1 == b.1
}

fn ev_stats(e: &Value, actual: &(String, String)) -> (f64, f64, f64) {
    let details = e.get("details").and_then(|v| v.as_array()).cloned().unwrap_or_default();
    let mut best = f64::NEG_INFINITY;
    let mut actual_ev = None;
    let mut risk = 0.0;
    for d in &details {
        let Some(rev) = d.get("review") else { continue };
        if !rev.is_object() || rev.as_object().map(|o| o.is_empty()).unwrap_or(true) {
            continue;
        }
        let ev = rev.get("pt_exp_total").and_then(|v| v.as_f64()).unwrap_or(0.0);
        if ev > best {
            best = ev;
        }
        let mv = first_move(d.get("moves"));
        if same_move(&mv, actual) {
            actual_ev = Some(ev);
            risk = rev
                .get("total_houjuu_prob_now")
                .and_then(|v| v.as_f64())
                .unwrap_or(0.0)
                * 100.0;
        }
    }
    if best == f64::NEG_INFINITY {
        best = 0.0;
    }
    (best, actual_ev.unwrap_or(best), risk)
}

fn round2(v: f64) -> f64 {
    (v * 100.0).round() / 100.0
}
fn round1(v: f64) -> f64 {
    (v * 10.0).round() / 10.0
}
fn round3(v: f64) -> f64 {
    (v * 1000.0).round() / 1000.0
}

fn log_rule(path: &Path) -> String {
    read_json(path)
        .ok()
        .and_then(|v| {
            v.get("rule")
                .and_then(|r| r.get("disp"))
                .and_then(|d| d.as_str())
                .map(|s| s.to_string())
        })
        .unwrap_or_default()
}

fn log_date(path: &Path) -> String {
    read_json(path)
        .ok()
        .and_then(|v| {
            v.get("title")
                .and_then(|t| t.as_array())
                .and_then(|a| a.get(1))
                .and_then(|d| d.as_str())
                .map(|s| s.to_string())
        })
        .unwrap_or_default()
}

fn save_game(lib: &Path, key: &str, game: &mut Value, report: &Path) -> Result<(), String> {
    game["cache_key"] = json!(key);
    game["source"]["report"] = json!(report.to_string_lossy());
    let dir = lib.join("games");
    fs::create_dir_all(&dir).map_err(|e| e.to_string())?;
    let path = dir.join(format!("{key}.json"));
    let text = serde_json::to_string_pretty(game).map_err(|e| e.to_string())?;
    write_atomic(&path, text.as_bytes())
}

fn report_of_game(lib: &Path, key: &str) -> Option<PathBuf> {
    let p = lib.join("games").join(format!("{key}.json"));
    let v = read_json(&p).ok()?;
    v.get("source")
        .and_then(|s| s.get("report"))
        .and_then(|r| r.as_str())
        .map(PathBuf::from)
        .filter(|p| p.is_file())
}

fn emit(json_mode: bool, v: Value) {
    if json_mode {
        let _guard = OUTPUT_LOCK.lock().unwrap_or_else(|e| e.into_inner());
        let stdout = std::io::stdout();
        let mut lock = stdout.lock();
        let _ = writeln!(lock, "{}", serde_json::to_string(&v).unwrap_or_default());
        let _ = lock.flush();
    } else if let Some(s) = v.get("message").and_then(|x| x.as_str()) {
        println!("{s}");
    }
}

static OUTPUT_LOCK: Mutex<()> = Mutex::new(());

fn tmp_path(path: &Path) -> PathBuf {
    let nanos = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_nanos())
        .unwrap_or(0);
    let name = format!(
        ".{}.tmp-{}-{nanos}",
        path.file_name()
            .and_then(|n| n.to_str())
            .unwrap_or("file"),
        std::process::id()
    );
    path.with_file_name(name)
}

fn write_atomic(path: &Path, data: &[u8]) -> Result<(), String> {
    let tmp = tmp_path(path);
    fs::write(&tmp, data).map_err(|e| format!("{}: {e}", tmp.display()))?;
    #[cfg(windows)]
    {
        let _ = fs::remove_file(path);
    }
    fs::rename(&tmp, path).map_err(|e| {
        let _ = fs::remove_file(&tmp);
        format!("{}: {e}", path.display())
    })
}

#[cfg(windows)]
#[repr(C)]
#[derive(Default)]
struct FileTime {
    low: u32,
    high: u32,
}

#[cfg(windows)]
#[link(name = "kernel32")]
extern "system" {
    fn OpenProcess(access: u32, inherit: i32, pid: u32) -> isize;
    fn CloseHandle(handle: isize) -> i32;
    fn GetExitCodeProcess(handle: isize, code: *mut u32) -> i32;
    fn GetCurrentProcess() -> isize;
    fn GetProcessTimes(
        handle: isize,
        creation: *mut FileTime,
        exit: *mut FileTime,
        kernel: *mut FileTime,
        user: *mut FileTime,
    ) -> i32;
}

fn pid_alive(pid: u32) -> bool {
    if pid == 0 {
        return false;
    }
    #[cfg(windows)]
    unsafe {
        const PROCESS_QUERY_LIMITED_INFORMATION: u32 = 0x1000;
        const STILL_ACTIVE: u32 = 259;
        let handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, 0, pid);
        if handle == 0 {
            // Access denied means the process exists but is protected.
            return std::io::Error::last_os_error().raw_os_error() == Some(5);
        }
        let mut code: u32 = 0;
        let ok = GetExitCodeProcess(handle, &mut code);
        CloseHandle(handle);
        if ok == 0 {
            return true;
        }
        code == STILL_ACTIVE
    }
    #[cfg(not(windows))]
    {
        Path::new(&format!("/proc/{pid}")).exists()
    }
}

/// Creation time of a process (Windows only), used to detect PID reuse.
fn process_start(pid: u32) -> Option<u64> {
    #[cfg(windows)]
    unsafe {
        const PROCESS_QUERY_LIMITED_INFORMATION: u32 = 0x1000;
        let handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, 0, pid);
        if handle == 0 {
            return None;
        }
        let mut creation = FileTime::default();
        let mut exit = FileTime::default();
        let mut kernel = FileTime::default();
        let mut user = FileTime::default();
        let ok = GetProcessTimes(handle, &mut creation, &mut exit, &mut kernel, &mut user);
        CloseHandle(handle);
        if ok == 0 {
            return None;
        }
        Some(((creation.high as u64) << 32) | creation.low as u64)
    }
    #[cfg(not(windows))]
    {
        let _ = pid;
        None
    }
}

fn current_process_start() -> Option<u64> {
    #[cfg(windows)]
    unsafe {
        let handle = GetCurrentProcess();
        let mut creation = FileTime::default();
        let mut exit = FileTime::default();
        let mut kernel = FileTime::default();
        let mut user = FileTime::default();
        let ok = GetProcessTimes(handle, &mut creation, &mut exit, &mut kernel, &mut user);
        if ok == 0 {
            return None;
        }
        Some(((creation.high as u64) << 32) | creation.low as u64)
    }
    #[cfg(not(windows))]
    {
        None
    }
}

#[derive(Default)]
struct LockInfo {
    pid: Option<u32>,
    start: Option<u64>,
}

fn lock_info(path: &Path) -> LockInfo {
    let mut info = LockInfo::default();
    let Ok(text) = fs::read_to_string(path) else {
        return info;
    };
    for line in text.lines() {
        if let Some(rest) = line.strip_prefix("pid=") {
            info.pid = rest.trim().parse().ok();
        } else if let Some(rest) = line.strip_prefix("start=") {
            info.start = rest.trim().parse().ok();
        }
    }
    info
}

fn lock_is_stale(path: &Path) -> bool {
    let info = lock_info(path);
    let Some(pid) = info.pid else {
        return false;
    };
    if !pid_alive(pid) {
        return true;
    }
    if let (Some(expected), Some(actual)) = (info.start, process_start(pid)) {
        if expected != actual {
            return true;
        }
    }
    false
}

fn cleanup_stale_locks(lib: &Path) {
    let dir = lib.join("locks");
    let Ok(rd) = fs::read_dir(&dir) else {
        return;
    };
    for entry in rd.flatten() {
        let path = entry.path();
        if lock_is_stale(&path) {
            let _ = fs::remove_file(&path);
        }
    }
}

/// Removes temporary reports left behind by processes that no longer exist.
fn cleanup_orphan_tmp(dir: &Path) {
    let Ok(rd) = fs::read_dir(dir) else {
        return;
    };
    for entry in rd.flatten() {
        let path = entry.path();
        let Some(name) = path.file_name().and_then(|n| n.to_str()) else {
            continue;
        };
        let Some(rest) = name.split(".tmp-").nth(1) else {
            continue;
        };
        let Some(pid_text) = rest.split('-').next() else {
            continue;
        };
        let Ok(pid) = pid_text.parse::<u32>() else {
            continue;
        };
        let old = fs::metadata(&path)
            .and_then(|m| m.modified())
            .ok()
            .and_then(|t| t.elapsed().ok())
            .map(|age| age > Duration::from_secs(60))
            .unwrap_or(false);
        if old && !pid_alive(pid) {
            let _ = fs::remove_file(&path);
        }
    }
}

fn acquire_lock(lib: &Path, key: &str, force: bool) -> Result<Option<LockGuard>, String> {
    let dir = lib.join("locks");
    fs::create_dir_all(&dir).map_err(|e| e.to_string())?;
    let path = dir.join(format!("{key}.lock"));
    let deadline = Instant::now() + Duration::from_secs(1800);
    loop {
        match fs::OpenOptions::new()
            .write(true)
            .create_new(true)
            .open(&path)
        {
            Ok(mut f) => {
                let _ = writeln!(f, "pid={}", std::process::id());
                if let Some(start) = current_process_start() {
                    let _ = writeln!(f, "start={start}");
                }
                return Ok(Some(LockGuard { path }));
            }
            Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => {
                if !force && report_of_game(lib, key).is_some() {
                    return Ok(None);
                }
                let stale = fs::metadata(&path)
                    .and_then(|m| m.modified())
                    .ok()
                    .and_then(|t| t.elapsed().ok())
                    .map(|age| age > Duration::from_secs(3600))
                    .unwrap_or(false);
                if stale || lock_is_stale(&path) {
                    let _ = fs::remove_file(&path);
                    continue;
                }
                if Instant::now() > deadline {
                    return Err("ожидание блокировки разбора истекло".into());
                }
                thread::sleep(Duration::from_millis(500));
            }
            Err(e) => return Err(format!("{}: {e}", path.display())),
        }
    }
}

/// Parses a reviewer stderr message into (stage, percent, kyoku, honba, junme).
fn parse_progress(msg: &str) -> Option<(String, f64, i64, i64, i64)> {
    if msg.contains("reviewing kyoku") {
        let toks: Vec<&str> = msg.split_whitespace().collect();
        let mut kyoku = 0;
        let mut honba = 0;
        let mut junme = 0;
        let mut pct = 0.0;
        let mut i = 0;
        while i < toks.len() {
            match toks[i] {
                "kyoku" if i + 1 < toks.len() => {
                    kyoku = toks[i + 1].parse().unwrap_or(0);
                    i += 2;
                }
                "honba" if i + 1 < toks.len() => {
                    honba = toks[i + 1].parse().unwrap_or(0);
                    i += 2;
                }
                "junme" if i + 1 < toks.len() => {
                    junme = toks[i + 1].parse().unwrap_or(0);
                    i += 2;
                }
                t if t.starts_with('(') => {
                    pct = t
                        .trim_start_matches('(')
                        .trim_end_matches('%')
                        .trim_end_matches(')')
                        .parse()
                        .unwrap_or(0.0);
                    i += 1;
                }
                _ => i += 1,
            }
        }
        return Some(("reviewing".into(), pct, kyoku, honba, junme));
    }
    if msg.contains("converting to mjai events") {
        return Some(("preparing".into(), 1.0, 0, 0, 0));
    }
    if msg.contains("writing output") {
        return Some(("writing".into(), 99.0, 0, 0, 0));
    }
    if msg.trim() == "complete" || msg.ends_with("\tcomplete") {
        return Some(("complete".into(), 100.0, 0, 0, 0));
    }
    None
}

fn current_active(counters: &Arc<Mutex<Counters>>) -> usize {
    counters
        .lock()
        .map(|c| c.active)
        .unwrap_or(0)
}

fn run_reviewer(
    cmd: &mut Command,
    file: &Path,
    kyoku_count: usize,
    ctx: &Ctx,
) -> Result<Vec<String>, String> {
    cmd.stdout(Stdio::null()).stderr(Stdio::piped());
    let mut child = cmd.spawn().map_err(|e| format!("reviewer: {e}"))?;
    let mut tail: VecDeque<String> = VecDeque::new();
    let mut last_pct = -1.0f64;
    let mut last_emit = Instant::now() - Duration::from_secs(10);
    let mut last_stage = String::new();
    let mut last_kyoku = (-1i64, -1i64);
    let mut last_junme = -1i64;
    if let Some(se) = child.stderr.take() {
        for line in BufReader::new(se).lines().map_while(Result::ok) {
            let msg = line
                .split_once('\t')
                .map(|(_, m)| m)
                .unwrap_or(line.as_str())
                .trim()
                .to_string();
            if msg.is_empty() {
                continue;
            }
            tail.push_back(msg.clone());
            if tail.len() > 20 {
                tail.pop_front();
            }
            let Some((stage, pct, kyoku, honba, junme)) = parse_progress(&msg) else {
                continue;
            };
            let mut pct = pct;
            if stage == "reviewing" && kyoku_count > 0 {
                let per = 95.0 / kyoku_count as f64;
                let within = (junme.clamp(0, 18) as f64 / 18.0) * per * 0.9;
                let floor = (kyoku as f64).mul_add(per, within);
                if floor > pct {
                    pct = floor.min(95.0);
                }
            }
            let stage_changed = stage != last_stage;
            let kyoku_changed = (kyoku, honba) != last_kyoku;
            let junme_changed = junme != last_junme;
            let due = last_emit.elapsed() >= Duration::from_millis(250);
            let advance = pct - last_pct >= 0.1;
            if !(stage_changed
                || (due && (kyoku_changed || junme_changed || advance))
                || pct >= 100.0)
            {
                continue;
            }
            last_stage = stage.clone();
            last_pct = pct;
            last_kyoku = (kyoku, honba);
            last_junme = junme;
            last_emit = Instant::now();
            let active = current_active(&ctx.counters);
            if ctx.json_mode {
                emit(
                    true,
                    json!({
                        "event":"progress","file":file.to_string_lossy(),
                        "percent":round1(pct),"stage":stage,
                        "kyoku":kyoku,"honba":honba,"junme":junme,
                        "active":active
                    }),
                );
            } else {
                println!(
                    "[{}/{}] {} {:.0}% {}",
                    active,
                    ctx.total,
                    file.file_name().and_then(|n| n.to_str()).unwrap_or(""),
                    pct,
                    stage
                );
                let _ = std::io::stdout().flush();
            }
        }
    }
    let status = child.wait().map_err(|e| format!("reviewer: {e}"))?;
    if !status.success() {
        let text = tail
            .iter()
            .rev()
            .take(6)
            .cloned()
            .collect::<Vec<_>>()
            .into_iter()
            .rev()
            .collect::<Vec<_>>()
            .join(" | ");
        return Err(if text.is_empty() {
            "reviewer завершился с ошибкой".to_string()
        } else {
            format!("reviewer завершился с ошибкой: {text}")
        });
    }
    Ok(tail.into_iter().collect())
}

fn bump(counters: &Arc<Mutex<Counters>>, done: bool, cached: bool, errors: bool) {
    if let Ok(mut c) = counters.lock() {
        if done {
            c.done += 1;
        }
        if cached {
            c.cached += 1;
        }
        if errors {
            c.errors += 1;
        }
    }
}

fn emit_error(_ctx: &Ctx, task: &Task, err: &str, counters: &Arc<Mutex<Counters>>) {
    emit(
        _ctx.json_mode,
        json!({"event":"file","file":task.path.to_string_lossy(),"status":"error","error":err}),
    );
    bump(counters, false, false, true);
    for alias in &task.aliases {
        emit(
            _ctx.json_mode,
            json!({"event":"file","file":alias.to_string_lossy(),"status":"error","error":err}),
        );
        bump(counters, false, false, true);
    }
}

fn process_task(task: &Task, ctx: &Ctx) {
    {
        if let Ok(mut c) = ctx.counters.lock() {
            c.active += 1;
        }
    }
    let _active = ActiveGuard(ctx.counters.clone());
    let file = task.path.to_string_lossy().to_string();

    let lock = match acquire_lock(&ctx.lib, &task.key, ctx.force) {
        Ok(v) => v,
        Err(e) => {
            emit_error(ctx, task, &e, &ctx.counters);
            return;
        }
    };
    let Some(_lock) = lock else {
        let game = read_json(&ctx.lib.join("games").join(format!("{}.json", task.key)))
            .unwrap_or(Value::Null);
        let report_path = ctx.lib.join("reports").join(format!("{}.json", task.key));
        emit(
            ctx.json_mode,
            json!({
                "event":"file","file":file,"status":"cached","key":task.key,
                "report":report_path.to_string_lossy(),"summary":game.get("summary")
            }),
        );
        bump(&ctx.counters, true, true, false);
        for alias in &task.aliases {
            emit(
                ctx.json_mode,
                json!({
                    "event":"file","file":alias.to_string_lossy(),"status":"cached",
                    "key":task.key,"report":report_path.to_string_lossy(),
                    "summary":game.get("summary")
                }),
            );
            bump(&ctx.counters, true, true, false);
        }
        return;
    };

    let report_path = ctx.lib.join("reports").join(format!("{}.json", task.key));
    let report_str = report_path.to_string_lossy().to_string();
    let tmp_report = tmp_path(&report_path);
    let log_str = task.source.log_path.to_string_lossy().to_string();
    let mut cmd = Command::new(&ctx.reviewer);
    cmd.args([
        "-e",
        "akochan",
        "-i",
        &log_str,
        "-a",
        &task.player.to_string(),
        "--akochan-dir",
        &ctx.akochan.to_string_lossy(),
        "--json",
        "-o",
        &tmp_report.to_string_lossy(),
        "--no-open",
    ]);
    cmd.args(["--akochan-tactics", &ctx.tactics.to_string_lossy()]);
    if !ctx.filter.is_empty() {
        cmd.args(["-k", &ctx.filter]);
    }
    cmd.env("OMP_NUM_THREADS", ctx.threads.to_string());
    emit(
        ctx.json_mode,
        json!({
            "event":"file","file":file,"status":"reviewing",
            "player":task.player,"key":task.key
        }),
    );
    if let Err(e) = run_reviewer(&mut cmd, &task.path, task.kyoku_count, ctx) {
        let _ = fs::remove_file(&tmp_report);
        emit_error(ctx, task, &e, &ctx.counters);
        return;
    }
    let report = match read_json(&tmp_report) {
        Ok(v) => v,
        Err(e) => {
            let _ = fs::remove_file(&tmp_report);
            emit_error(ctx, task, &e, &ctx.counters);
            return;
        }
    };
    #[cfg(windows)]
    {
        let _ = fs::remove_file(&report_path);
    }
    if let Err(e) = fs::rename(&tmp_report, &report_path) {
        let _ = fs::remove_file(&tmp_report);
        emit_error(ctx, task, &format!("{}: {e}", report_path.display()), &ctx.counters);
        return;
    }
    let mut game = extract_metrics(&report, task.player, &task.name, &task.source, &ctx.filter);
    if let Err(e) = save_game(&ctx.lib, &task.key, &mut game, &report_path) {
        emit_error(ctx, task, &e, &ctx.counters);
        return;
    }
    emit(
        ctx.json_mode,
        json!({
            "event":"file","file":file,"status":"reviewed","key":task.key,
            "report":report_str,"summary":game.get("summary")
        }),
    );
    bump(&ctx.counters, true, false, false);
    for alias in &task.aliases {
        emit(
            ctx.json_mode,
            json!({
                "event":"file","file":alias.to_string_lossy(),"status":"cached",
                "key":task.key,"report":report_str,"summary":game.get("summary")
            }),
        );
        bump(&ctx.counters, true, true, false);
    }
}

fn cmd_add(args: &[String]) -> Result<(), String> {
    let mut paths = Vec::new();
    let mut nick = String::new();
    let mut player: Option<u8> = None;
    let mut filter = String::new();
    let mut force = false;
    let mut json_mode = false;
    let mut lib_arg: Option<String> = None;
    let mut reviewer_arg: Option<String> = None;
    let mut akochan_arg: Option<String> = None;
    let mut tactics_arg: Option<String> = None;
    let mut import_arg: Option<String> = None;
    let mut threads = 1u32;
    let mut jobs = 1usize;
    let mut i = 0;
    while i < args.len() {
        match args[i].as_str() {
            "--name" if i + 1 < args.len() => {
                nick = args[i + 1].clone();
                i += 2;
            }
            "--player" if i + 1 < args.len() => {
                player = args[i + 1].parse().ok();
                i += 2;
            }
            "--kyoku" if i + 1 < args.len() => {
                filter = args[i + 1].clone();
                i += 2;
            }
            "--threads" if i + 1 < args.len() => {
                threads = args[i + 1].parse().unwrap_or(1);
                i += 2;
            }
            "--jobs" | "-j" if i + 1 < args.len() => {
                jobs = args[i + 1].parse().unwrap_or(1).max(1);
                i += 2;
            }
            "--library" if i + 1 < args.len() => {
                lib_arg = Some(args[i + 1].clone());
                i += 2;
            }
            "--reviewer" if i + 1 < args.len() => {
                reviewer_arg = Some(args[i + 1].clone());
                i += 2;
            }
            "--akochan" if i + 1 < args.len() => {
                akochan_arg = Some(args[i + 1].clone());
                i += 2;
            }
            "--tactics" if i + 1 < args.len() => {
                tactics_arg = Some(args[i + 1].clone());
                i += 2;
            }
            "--import-tool" if i + 1 < args.len() => {
                import_arg = Some(args[i + 1].clone());
                i += 2;
            }
            "--force" => {
                force = true;
                i += 1;
            }
            "--json" | "--json-progress" => {
                json_mode = true;
                i += 1;
            }
            a if a.starts_with('-') => {
                return Err(format!("unknown option {a}"));
            }
            _ => {
                paths.push(args[i].clone());
                i += 1;
            }
        }
    }

    let inputs = collect_paths(&paths);
    if inputs.is_empty() {
        return Err("no input files".into());
    }
    let lib = library_dir(lib_arg.as_deref());
    fs::create_dir_all(lib.join("reports")).map_err(|e| e.to_string())?;
    fs::create_dir_all(lib.join("games")).map_err(|e| e.to_string())?;
    cleanup_stale_locks(&lib);
    cleanup_orphan_tmp(&lib.join("reports"));

    let reviewer = find_reviewer(reviewer_arg.as_deref()).ok_or("mjai-reviewer not found")?;
    let akochan = find_akochan(akochan_arg.as_deref()).ok_or("akochan not found")?;
    let tactics = find_tactics(tactics_arg.as_deref()).ok_or("tactics.json not found")?;
    let import = find_mr_import(import_arg.as_deref());

    let counters = Arc::new(Mutex::new(Counters::default()));
    let ctx = Arc::new(Ctx {
        lib: lib.clone(),
        reviewer,
        akochan,
        tactics: tactics.clone(),
        filter: filter.clone(),
        threads,
        json_mode,
        force,
        total: inputs.len(),
        counters: counters.clone(),
    });

    // Stage 1: prepare sources, detect players and cache hits sequentially.
    let mut tasks: Vec<Task> = Vec::new();
    let mut seen: HashMap<String, usize> = HashMap::new();
    for path in inputs {
        emit(json_mode, json!({"event":"start","file":path.to_string_lossy()}));
        let source = match prepare_source(&path, import.as_deref(), &lib) {
            Ok(s) => s,
            Err(e) => {
                bump(&counters, false, false, true);
                emit(json_mode, json!({"event":"file","file":path.to_string_lossy(),"status":"error","error":e}));
                continue;
            }
        };
        let log = match log_value(&source.log_path) {
            Ok(v) => v,
            Err(e) => {
                bump(&counters, false, false, true);
                emit(json_mode, json!({"event":"file","file":path.to_string_lossy(),"status":"error","error":e}));
                continue;
            }
        };
        let mut p = player;
        if p.is_none() && !nick.is_empty() {
            p = match_player(&source.names, &nick);
        }
        if p.is_none() {
            p = source.player_hint;
        }
        let Some(player) = p else {
            if let Ok(mut c) = counters.lock() {
                c.needs += 1;
            }
            emit(json_mode, json!({
                "event":"file","file":path.to_string_lossy(),"status":"needs_player",
                "names": source.names
            }));
            continue;
        };
        let key = cache_key(&log, player, &filter, Some(tactics.as_path()));
        if !force {
            if let Some(report_path) = report_of_game(&lib, &key) {
                let game = read_json(&lib.join("games").join(format!("{key}.json"))).unwrap_or(Value::Null);
                bump(&counters, true, true, false);
                emit(json_mode, json!({
                    "event":"file","file":path.to_string_lossy(),"status":"cached",
                    "key":key,"report":report_path.to_string_lossy(),
                    "summary":game.get("summary")
                }));
                continue;
            }
        }
        if let Some(&idx) = seen.get(&key) {
            tasks[idx].aliases.push(path.clone());
            continue;
        }
        let name = if !nick.is_empty() {
            nick.clone()
        } else {
            source.names.get(player as usize).cloned().unwrap_or_default()
        };
        seen.insert(key.clone(), tasks.len());
        tasks.push(Task {
            path,
            source,
            player,
            key,
            name,
            kyoku_count: kyoku_count(&log),
            aliases: Vec::new(),
        });
    }

    // Stage 2: parallel workers.
    let workers = jobs.min(tasks.len()).max(1);
    let queue = Arc::new(Mutex::new(VecDeque::from(tasks)));
    let mut handles = Vec::new();
    for _ in 0..workers {
        let q = queue.clone();
        let c = ctx.clone();
        handles.push(thread::spawn(move || loop {
            let task = {
                let mut q = q.lock().unwrap_or_else(|e| e.into_inner());
                q.pop_front()
            };
            let Some(task) = task else { break };
            process_task(&task, &c);
        }));
    }
    for h in handles {
        let _ = h.join();
    }

    let c = counters.lock().unwrap_or_else(|e| e.into_inner());
    emit(json_mode, json!({
        "event":"summary","done":c.done,"cached":c.cached,
        "errors":c.errors,"needs_player":c.needs
    }));
    Ok(())
}

fn cmd_list(args: &[String]) -> Result<(), String> {
    let mut lib_arg = None;
    let mut json_mode = false;
    let mut i = 0;
    while i < args.len() {
        match args[i].as_str() {
            "--library" if i + 1 < args.len() => {
                lib_arg = Some(args[i + 1].clone());
                i += 2;
            }
            "--json" => {
                json_mode = true;
                i += 1;
            }
            _ => i += 1,
        }
    }
    let lib = library_dir(lib_arg.as_deref());
    let dir = lib.join("games");
    let mut games = Vec::new();
    if let Ok(rd) = fs::read_dir(&dir) {
        for e in rd.flatten() {
            if let Ok(v) = read_json(&e.path()) {
                games.push(v);
            }
        }
    }
    if json_mode {
        println!("{}", serde_json::to_string(&games).unwrap_or_default());
    } else {
        for g in &games {
            let s = &g["summary"];
            println!(
                "{} {} rating={} match={}% errors={}",
                g["played_at"].as_str().unwrap_or(""),
                g["rule"].as_str().unwrap_or(""),
                s["rating"], s["match_pct"], s["disagree"]
            );
        }
    }
    Ok(())
}

#[derive(Clone, Copy)]
struct ErrorThresholds {
    inaccuracy: f64,
    mistake: f64,
    blunder: f64,
}

impl Default for ErrorThresholds {
    fn default() -> Self {
        Self { inaccuracy: 0.2, mistake: 1.0, blunder: 3.0 }
    }
}

impl ErrorThresholds {
    fn normalized(mut self) -> Self {
        if self.inaccuracy < 0.0 { self.inaccuracy = 0.0; }
        if self.mistake < self.inaccuracy { self.mistake = self.inaccuracy; }
        if self.blunder < self.mistake { self.blunder = self.mistake; }
        self
    }
}

fn game_error_counts(v: &Value, t: ErrorThresholds) -> (i64, i64, i64, i64) {
    // Returns (all errors, inaccuracies, mistakes, blunders).
    if let Some(arr) = v.get("decisions").and_then(|d| d.as_array()) {
        let mut inacc = 0i64;
        let mut mist = 0i64;
        let mut blunder = 0i64;
        for d in arr {
            if let Some(loss) = d.get("ev_loss").and_then(|x| x.as_f64()) {
                if loss > t.blunder {
                    blunder += 1;
                } else if loss > t.mistake {
                    mist += 1;
                } else if loss > t.inaccuracy {
                    inacc += 1;
                }
            } else if d.get("acceptance").and_then(|a| a.as_str()) == Some("disagree") {
                mist += 1;
            }
        }
        (inacc + mist + blunder, inacc, mist, blunder)
    } else {
        let d = v["summary"]["disagree"].as_i64().unwrap_or(0);
        (d, 0, 0, 0)
    }
}

fn game_kyoku_errors(v: &Value, t: ErrorThresholds) -> Option<std::collections::HashMap<i64, i64>> {
    let arr = v.get("decisions").and_then(|d| d.as_array())?;
    let mut map = std::collections::HashMap::new();
    for d in arr {
        let is_err = if let Some(loss) = d.get("ev_loss").and_then(|x| x.as_f64()) {
            loss > t.inaccuracy
        } else {
            d.get("acceptance").and_then(|a| a.as_str()) == Some("disagree")
        };
        if is_err {
            let k = d["kyoku"].as_i64().unwrap_or(0);
            *map.entry(k).or_insert(0) += 1;
        }
    }
    Some(map)
}

fn cmd_stats(args: &[String]) -> Result<(), String> {
    let mut lib_arg = None;
    let mut json_mode = false;
    let mut nick = String::new();
    let mut thresholds = ErrorThresholds::default();
    let mut i = 0;
    while i < args.len() {
        match args[i].as_str() {
            "--library" if i + 1 < args.len() => {
                lib_arg = Some(args[i + 1].clone());
                i += 2;
            }
            "--name" if i + 1 < args.len() => {
                nick = args[i + 1].clone();
                i += 2;
            }
            "--inaccuracy-threshold" if i + 1 < args.len() => {
                if let Ok(v) = args[i + 1].parse() { thresholds.inaccuracy = v; }
                i += 2;
            }
            "--mistake-threshold" if i + 1 < args.len() => {
                if let Ok(v) = args[i + 1].parse() { thresholds.mistake = v; }
                i += 2;
            }
            "--blunder-threshold" if i + 1 < args.len() => {
                if let Ok(v) = args[i + 1].parse() { thresholds.blunder = v; }
                i += 2;
            }
            "--json" => {
                json_mode = true;
                i += 1;
            }
            _ => i += 1,
        }
    }
    thresholds = thresholds.normalized();
    let lib = library_dir(lib_arg.as_deref());
    let dir = lib.join("games");
    let logs_dir = lib.join("logs");
    let mut games = Vec::new();
    if let Ok(rd) = fs::read_dir(&dir) {
        for e in rd.flatten() {
            if let Ok(v) = read_json(&e.path()) {
                if v["partial"]["is_partial"].as_bool().unwrap_or(false) {
                    continue;
                }
                if !nick.is_empty() {
                    let pn = v["player"]["name"].as_str().unwrap_or("");
                    if pn.trim().to_lowercase() != nick.trim().to_lowercase() {
                        continue;
                    }
                }
                games.push(v);
            }
        }
    }
    games.sort_by(|a, b| {
        b["played_at"].as_str().unwrap_or("").cmp(a["played_at"].as_str().unwrap_or(""))
    });
    let mut total_games = 0i64;
    let mut total_decisions = 0i64;
    let mut agree = 0i64;
    let mut disagree = 0i64;
    let mut rating_sum = 0.0;
    let mut ev_loss = 0.0;
    let mut by_kyoku: BTreeMap<i64, (i64, i64, i64, f64)> = BTreeMap::new();
    let mut by_junme: BTreeMap<i64, (i64, i64, i64, f64)> = BTreeMap::new();
    let mut by_moves: BTreeMap<String, (i64, i64, f64)> = BTreeMap::new();
    let mut by_seats: BTreeMap<i64, (i64, i64, f64)> = BTreeMap::new();
    let mut by_rules: BTreeMap<String, (i64, i64, i64, f64, f64)> = BTreeMap::new();
    let mut place_counts = [0i64; 4];
    let mut place_sum = 0i64;
    let mut place_games = 0i64;
    let mut overview = OverviewStats::default();
    let mut game_errors: Vec<i64> = Vec::with_capacity(games.len());
    for g in &games {
        total_games += 1;
        let player_id = g["player"]["id"].as_u64();
        if let Some(pid) = player_id {
            let log_path = resolve_game_log_path(g, &logs_dir);
            if let Ok(log_text) = fs::read_to_string(&log_path) {
                if let Ok(log) = serde_json::from_str::<Value>(&log_text) {
                    if let Some(p) = final_place(&log, pid as u8) {
                        if (1..=4).contains(&p) {
                            place_counts[p - 1] += 1;
                            place_sum += p as i64;
                            place_games += 1;
                        }
                    }
                }
                overview_for_log(&log_text, pid as u8, &mut overview);
            }
        }
        let s = &g["summary"];
        let (errs, _, _, _) = game_error_counts(g, thresholds);
        game_errors.push(errs);
        total_decisions += s["total"].as_i64().unwrap_or(0);
        agree += s["agree"].as_i64().unwrap_or(0);
        disagree += errs;
        rating_sum += s["rating"].as_f64().unwrap_or(0.0);
        ev_loss += s["ev_loss_total"].as_f64().unwrap_or(0.0);
        let kyoku_errs = game_kyoku_errors(g, thresholds);
        if let Some(arr) = g.get("by_kyoku").and_then(|v| v.as_array()) {
            for k in arr {
                let key = k["kyoku"].as_i64().unwrap_or(0);
                let e = by_kyoku.entry(key).or_insert((0, 0, 0, 0.0));
                e.0 += k["entries"].as_i64().unwrap_or(0);
                e.1 += k["agree"].as_i64().unwrap_or(0);
                let d = match &kyoku_errs {
                    Some(m) => *m.get(&key).unwrap_or(&0),
                    None => k["disagree"].as_i64().unwrap_or(0),
                };
                e.2 += d;
                e.3 += k["ev_loss"].as_f64().unwrap_or(0.0);
            }
        }
        if let Some(arr) = g.get("by_junme").and_then(|v| v.as_array()) {
            for k in arr {
                let key = k["junme"].as_i64().unwrap_or(0);
                let e = by_junme.entry(key).or_insert((0, 0, 0, 0.0));
                e.0 += k["entries"].as_i64().unwrap_or(0);
                e.1 += k["agree"].as_i64().unwrap_or(0);
                e.2 += k["disagree"].as_i64().unwrap_or(0);
                e.3 += k["ev_loss"].as_f64().unwrap_or(0.0);
            }
        }
        let rule = g["rule"].as_str().unwrap_or("").to_string();
        let r = by_rules.entry(rule).or_insert((0, 0, 0, 0.0, 0.0));
        r.0 += 1;
        r.4 += s["rating"].as_f64().unwrap_or(0.0);
        if let Some(dec) = g.get("decisions").and_then(|v| v.as_array()) {
            for d in dec {
                let mt = d["move_type"].as_str().unwrap_or("").to_string();
                let acc = d["acceptance"].as_str().unwrap_or("");
                let loss = d["ev_loss"].as_f64().unwrap_or(0.0);
                let agree_inc = if acc == "agree" { 1i64 } else { 0i64 };
                let m = by_moves.entry(mt).or_insert((0, 0, 0.0));
                m.0 += 1;
                m.1 += agree_inc;
                m.2 += loss;
                let seat = d["seat"].as_i64().unwrap_or(0);
                let st = by_seats.entry(seat).or_insert((0, 0, 0.0));
                st.0 += 1;
                st.1 += agree_inc;
                st.2 += loss;
                r.1 += 1;
                r.2 += agree_inc;
                r.3 += loss;
            }
        }
    }
    let by_kyoku_json: Vec<Value> = by_kyoku
        .into_iter()
        .map(|(k, (t, a, d, l))| json!({"kyoku": k, "entries": t, "agree": a, "disagree": d, "ev_loss": round3(l)}))
        .collect();
    let by_junme_json: Vec<Value> = by_junme
        .into_iter()
        .map(|(k, (t, a, d, l))| json!({"junme": k, "entries": t, "agree": a, "disagree": d, "ev_loss": round3(l)}))
        .collect();
    let by_moves_json: Vec<Value> = by_moves
        .into_iter()
        .map(|(k, (t, a, l))| json!({"move_type": k, "entries": t, "agree": a, "ev_loss": round3(l)}))
        .collect();
    let by_seats_json: Vec<Value> = by_seats
        .into_iter()
        .map(|(k, (t, a, l))| json!({"seat": k, "entries": t, "agree": a, "ev_loss": round3(l)}))
        .collect();
    let by_rules_json: Vec<Value> = by_rules
        .into_iter()
        .map(|(k, (g, t, a, l, rs))| json!({
            "rule": k, "games": g, "entries": t, "agree": a,
            "ev_loss": round3(l),
            "rating_avg": round3(if g > 0 { rs / g as f64 } else { 0.0 })
        }))
        .collect();
    let summary = json!({
        "games": total_games,
        "decisions": total_decisions,
        "rating_avg": round3(if total_games > 0 { rating_sum / total_games as f64 } else { 0.0 }),
        "match_pct": round3(if total_decisions > 0 { agree as f64 * 100.0 / total_decisions as f64 } else { 0.0 }),
        "error_pct": round3(if total_decisions > 0 { disagree as f64 * 100.0 / total_decisions as f64 } else { 0.0 }),
        "ev_loss_total": round3(ev_loss),
        "ev_loss_avg": round3(if total_decisions > 0 { ev_loss / total_decisions as f64 } else { 0.0 }),
        "place_avg": round3(if place_games > 0 { place_sum as f64 / place_games as f64 } else { 0.0 }),
        "place_counts": place_counts,
    });
    let overview_json = json!({
        "games_parsed": overview.games_parsed,
        "hands": overview.hands,
        "hand_wins": overview.hand_wins,
        "hand_dealins": overview.hand_dealins,
        "hand_draws": overview.hand_draws,
        "hand_other_wins": overview.hand_other_wins,
        "wins_tsumo": overview.wins_tsumo,
        "wins_ron": overview.wins_ron,
        "wins_riichi": overview.wins_riichi,
        "wins_damaten": overview.wins_damaten,
        "wins_open": overview.wins_open,
        "deals_riichi": overview.deals_riichi,
        "deals_damaten": overview.deals_damaten,
        "deals_open": overview.deals_open,
        "riichi_hands": overview.riichi_hands,
        "call_hands": overview.call_hands,
        "place_avg": round3(if place_games > 0 { place_sum as f64 / place_games as f64 } else { 0.0 }),
        "place_counts": place_counts,
    });
    if json_mode {
        let light: Vec<Value> = games
            .iter()
            .enumerate()
            .map(|(idx, g)| {
                let place = game_place(g, &logs_dir);
                let mut sm = g.get("summary").cloned().unwrap_or(Value::Null);
                if sm.is_object() {
                    sm["disagree"] = json!(game_errors[idx]);
                }
                json!({
                    "cache_key": g.get("cache_key"),
                    "played_at": g.get("played_at"),
                    "rule": g.get("rule"),
                    "player": g.get("player"),
                    "place": place,
                    "partial": g.get("partial"),
                    "summary": sm,
                    "source": g.get("source"),
                    "by_kyoku": g.get("by_kyoku"),
                })
            })
            .collect();
        println!("{}", serde_json::to_string(&json!({
            "summary": summary, "overview": overview_json, "games": light,
            "by_kyoku": by_kyoku_json, "by_junme": by_junme_json,
            "by_moves": by_moves_json, "by_seat": by_seats_json,
            "by_rule": by_rules_json
        })).unwrap_or_default());
    } else {
        println!("{}", serde_json::to_string_pretty(&summary).unwrap_or_default());
    }
    Ok(())
}

fn path_key(p: &Path) -> String {
    let canon = fs::canonicalize(p).unwrap_or_else(|_| p.to_path_buf());
    let s = canon.to_string_lossy().to_string();
    #[cfg(windows)]
    {
        return s.to_lowercase();
    }
    #[cfg(not(windows))]
    {
        s
    }
}

fn log_source_kind(name: &str) -> &'static str {
    if name.starts_with("majsoul-") {
        "majsoul"
    } else if name.starts_with("html-") {
        "html"
    } else {
        "tenhou"
    }
}

fn cmd_library(args: &[String]) -> Result<(), String> {
    let mut lib_arg = None;
    let mut json_mode = false;
    let mut thresholds = ErrorThresholds::default();
    let mut i = 0;
    while i < args.len() {
        match args[i].as_str() {
            "--library" if i + 1 < args.len() => {
                lib_arg = Some(args[i + 1].clone());
                i += 2;
            }
            "--inaccuracy-threshold" if i + 1 < args.len() => {
                if let Ok(v) = args[i + 1].parse() { thresholds.inaccuracy = v; }
                i += 2;
            }
            "--mistake-threshold" if i + 1 < args.len() => {
                if let Ok(v) = args[i + 1].parse() { thresholds.mistake = v; }
                i += 2;
            }
            "--blunder-threshold" if i + 1 < args.len() => {
                if let Ok(v) = args[i + 1].parse() { thresholds.blunder = v; }
                i += 2;
            }
            "--json" => {
                json_mode = true;
                i += 1;
            }
            _ => i += 1,
        }
    }
    thresholds = thresholds.normalized();
    let lib = library_dir(lib_arg.as_deref());
    let games_dir = lib.join("games");
    let reports_dir = lib.join("reports");
    let logs_dir = lib.join("logs");
    let mut entries: Vec<Value> = Vec::new();
    let mut referenced: HashSet<String> = HashSet::new();
    let mut processed = 0usize;
    let mut partial = 0usize;

    if let Ok(rd) = fs::read_dir(&games_dir) {
        for e in rd.flatten() {
            let path = e.path();
            if path.extension().and_then(|x| x.to_str()) != Some("json") {
                continue;
            }
            let Ok(v) = read_json(&path) else { continue };
            let key = v
                .get("cache_key")
                .and_then(|x| x.as_str())
                .map(|s| s.to_string())
                .or_else(|| {
                    path.file_stem()
                        .and_then(|s| s.to_str())
                        .map(|s| s.to_string())
                })
                .unwrap_or_default();
            let source_log = v["source"]["log"].as_str().unwrap_or("").to_string();
            let log_path = resolve_game_log_path(&v, &logs_dir);
            if !source_log.is_empty() {
                referenced.insert(path_key(&log_path));
            }
            let place = game_place(&v, &logs_dir);
            let key_report = reports_dir.join(format!("{key}.json"));
            let report_path = if key_report.is_file() {
                key_report
            } else {
                v["source"]["report"]
                    .as_str()
                    .filter(|s| !s.is_empty())
                    .map(PathBuf::from)
                    .unwrap_or_else(|| reports_dir.join(format!("{key}.json")))
            };
            let is_partial = v["partial"]["is_partial"].as_bool().unwrap_or(false);
            processed += 1;
            if is_partial {
                partial += 1;
            }
            let (errs, _, _, _) = game_error_counts(&v, thresholds);
            let mut sm = v.get("summary").cloned().unwrap_or(Value::Null);
            if sm.is_object() {
                sm["disagree"] = json!(errs);
            }
            entries.push(json!({
                "kind": "game",
                "cache_key": key,
                "played_at": v.get("played_at").cloned().unwrap_or(json!("")),
                "rule": v.get("rule").cloned().unwrap_or(json!("")),
                "player": v.get("player").cloned().unwrap_or(Value::Null),
                "place": place,
                "summary": sm,
                "partial": is_partial,
                "kyokus": v.get("kyokus").and_then(|k| k.as_array()).map(|a| a.len()).unwrap_or(0),
                "source": {
                    "kind": v["source"]["kind"].as_str().unwrap_or(""),
                    "path": v["source"]["path"].as_str().unwrap_or(""),
                    "log": log_path.to_string_lossy(),
                    "report": report_path.to_string_lossy(),
                },
                "log_exists": log_path.is_file(),
                "report_exists": report_path.is_file(),
            }));
        }
    }

    let mut unprocessed = 0usize;
    if let Ok(rd) = fs::read_dir(&logs_dir) {
        for e in rd.flatten() {
            let path = e.path();
            if path.extension().and_then(|x| x.to_str()) != Some("json") {
                continue;
            }
            if referenced.contains(&path_key(&path)) {
                continue;
            }
            let Ok(v) = read_json(&path) else { continue };
            let Some(kyokus) = v.get("log").and_then(|l| l.as_array()) else {
                continue;
            };
            let name = path
                .file_name()
                .and_then(|s| s.to_str())
                .unwrap_or("")
                .to_string();
            let date = v
                .get("title")
                .and_then(|t| t.as_array())
                .and_then(|a| a.get(1))
                .and_then(|d| d.as_str())
                .unwrap_or("")
                .to_string();
            let rule = v["rule"]["disp"].as_str().unwrap_or("").to_string();
            let names = v
                .get("name")
                .and_then(|n| n.as_array())
                .cloned()
                .map(Value::Array)
                .unwrap_or_else(|| json!([]));
            unprocessed += 1;
            entries.push(json!({
                "kind": "log",
                "cache_key": "",
                "played_at": date,
                "rule": rule,
                "player": {"id": 0, "name": ""},
                "place": Value::Null,
                "summary": Value::Null,
                "partial": false,
                "kyokus": kyokus.len(),
                "names": names,
                "source": {
                    "kind": log_source_kind(&name),
                    "path": path.to_string_lossy(),
                    "log": path.to_string_lossy(),
                    "report": "",
                },
                "log_exists": true,
                "report_exists": false,
            }));
        }
    }

    entries.sort_by(|a, b| {
        b["played_at"]
            .as_str()
            .unwrap_or("")
            .cmp(a["played_at"].as_str().unwrap_or(""))
    });
    let summary = json!({
        "total": entries.len(),
        "processed": processed,
        "partial": partial,
        "unprocessed": unprocessed,
    });
    if json_mode {
        println!(
            "{}",
            serde_json::to_string(&json!({"summary": summary, "entries": entries}))
                .unwrap_or_default()
        );
    } else {
        println!("Всего: {} (обработано: {}, частичных: {}, не разобрано: {})",
            entries.len(), processed, partial, unprocessed);
        for e in &entries {
            println!(
                "{}\t{}\t{}\t{}\t{}",
                e["played_at"].as_str().unwrap_or(""),
                e["player"]["name"].as_str().unwrap_or(""),
                e["rule"].as_str().unwrap_or(""),
                e["source"]["kind"].as_str().unwrap_or(""),
                if e["kind"] == "game" { "обработана" } else { "не разобрана" },
            );
        }
    }
    Ok(())
}

fn cmd_adopt(args: &[String]) -> Result<(), String> {
    let mut log_path = None;
    let mut report_path = None;
    let mut player: Option<u8> = None;
    let mut nick = String::new();
    let mut filter = String::new();
    let mut lib_arg = None;
    let mut tactics_arg = None;
    let mut i = 0;
    while i < args.len() {
        match args[i].as_str() {
            "--log" if i + 1 < args.len() => {
                log_path = Some(PathBuf::from(&args[i + 1]));
                i += 2;
            }
            "--report" if i + 1 < args.len() => {
                report_path = Some(PathBuf::from(&args[i + 1]));
                i += 2;
            }
            "--player" if i + 1 < args.len() => {
                player = args[i + 1].parse().ok();
                i += 2;
            }
            "--name" if i + 1 < args.len() => {
                nick = args[i + 1].clone();
                i += 2;
            }
            "--kyoku" if i + 1 < args.len() => {
                filter = args[i + 1].clone();
                i += 2;
            }
            "--library" if i + 1 < args.len() => {
                lib_arg = Some(args[i + 1].clone());
                i += 2;
            }
            "--tactics" if i + 1 < args.len() => {
                tactics_arg = Some(args[i + 1].clone());
                i += 2;
            }
            _ => i += 1,
        }
    }
    let log_path = log_path.ok_or("--log is required")?;
    let report_path = report_path.ok_or("--report is required")?;
    let player = player.ok_or("--player is required")?;
    if player > 3 {
        return Err("player must be 0..3".into());
    }
    let lib = library_dir(lib_arg.as_deref());
    fs::create_dir_all(lib.join("reports")).map_err(|e| e.to_string())?;
    fs::create_dir_all(lib.join("games")).map_err(|e| e.to_string())?;
    let log = read_json(&log_path)?;
    let report = read_json(&report_path)?;
    if report.get("review").is_none() {
        return Err("report has no review".into());
    }
    let names = names_of(&log);
    let tactics = find_tactics(tactics_arg.as_deref());
    let key = cache_key(&log, player, &filter, tactics.as_deref());
    let source = Source {
        log_path: log_path.clone(),
        names: names.clone(),
        player_hint: None,
        source_kind: "tenhou".into(),
        display_path: log_path,
    };
    let name = if nick.is_empty() {
        names.get(player as usize).cloned().unwrap_or_default()
    } else {
        nick
    };
    let mut game = extract_metrics(&report, player, &name, &source, &filter);
    save_game(&lib, &key, &mut game, &report_path)?;
    println!("{}", serde_json::to_string(&json!({"event":"adopted","key":key})).unwrap_or_default());
    Ok(())
}

fn cmd_check(args: &[String]) -> Result<(), String> {
    let mut log_path = None;
    let mut player: Option<u8> = None;
    let mut filter = String::new();
    let mut lib_arg = None;
    let mut tactics_arg = None;
    let mut i = 0;
    while i < args.len() {
        match args[i].as_str() {
            "--log" if i + 1 < args.len() => {
                log_path = Some(PathBuf::from(&args[i + 1]));
                i += 2;
            }
            "--player" if i + 1 < args.len() => {
                player = args[i + 1].parse().ok();
                i += 2;
            }
            "--kyoku" if i + 1 < args.len() => {
                filter = args[i + 1].clone();
                i += 2;
            }
            "--library" if i + 1 < args.len() => {
                lib_arg = Some(args[i + 1].clone());
                i += 2;
            }
            "--tactics" if i + 1 < args.len() => {
                tactics_arg = Some(args[i + 1].clone());
                i += 2;
            }
            _ => i += 1,
        }
    }
    let log_path = log_path.ok_or("--log is required")?;
    let player = player.ok_or("--player is required")?;
    let lib = library_dir(lib_arg.as_deref());
    let log = read_json(&log_path)?;
    let tactics = find_tactics(tactics_arg.as_deref());
    let key = cache_key(&log, player, &filter, tactics.as_deref());
    if let Some(report) = report_of_game(&lib, &key) {
        let game = read_json(&lib.join("games").join(format!("{key}.json")))
            .unwrap_or(Value::Null);
        println!("{}", serde_json::to_string(&json!({
            "cached": true,
            "key": key,
            "report": report.to_string_lossy(),
            "played_at": game.get("played_at"),
            "rule": game.get("rule"),
            "summary": game.get("summary"),
        })).unwrap_or_default());
    } else {
        println!("{}", serde_json::to_string(&json!({
            "cached": false,
            "key": key,
        })).unwrap_or_default());
    }
    Ok(())
}

fn usage() {
    eprintln!("usage:");
    eprintln!("  mr-batch add [--name NICK] [--player N] [--kyoku LIST] [--jobs N] [--force] [--json] FILES/DIRS...");
    eprintln!("  mr-batch adopt --log LOG --report REPORT --player N [--kyoku LIST]");
    eprintln!("  mr-batch check --log LOG --player N [--kyoku LIST]");
    eprintln!("  mr-batch list [--json]");
    eprintln!("  mr-batch library [--json]");
    eprintln!("  mr-batch stats [--name NICK] [--json]");
}

fn main() {
    migrate_legacy_home();
    let args: Vec<String> = env::args().skip(1).collect();
    if args.is_empty() {
        usage();
        std::process::exit(2);
    }
    let res = match args[0].as_str() {
        "add" => cmd_add(&args[1..]),
        "adopt" => cmd_adopt(&args[1..]),
        "check" => cmd_check(&args[1..]),
        "library" => cmd_library(&args[1..]),
        "list" => cmd_list(&args[1..]),
        "stats" => cmd_stats(&args[1..]),
        _ => {
            usage();
            std::process::exit(2);
        }
    };
    if let Err(e) = res {
        eprintln!("mr-batch: {e}");
        std::process::exit(1);
    }
}
