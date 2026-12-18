use serde_json::{json, Value};
use sha2::{Digest, Sha256};
use std::collections::BTreeMap;
use std::env;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::time::{SystemTime, UNIX_EPOCH};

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

fn library_dir(cli: Option<&str>) -> PathBuf {
    if let Some(p) = cli {
        return PathBuf::from(p);
    }
    if let Ok(v) = env::var("MR_LIBRARY") {
        return PathBuf::from(v);
    }
    if let Ok(v) = env::var("LOCALAPPDATA") {
        return PathBuf::from(v).join("mahjong-reviewer").join("library");
    }
    if let Ok(v) = env::var("HOME") {
        return PathBuf::from(v).join(".local/share/mahjong-reviewer/library");
    }
    PathBuf::from("library")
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

struct Source {
    log_path: PathBuf,
    names: Vec<String>,
    player_hint: Option<u8>,
    source_kind: String,
    display_path: PathBuf,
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
        let converted = logs_dir.join(format!("html-{}.tenhou.json", now_secs()));
        run_capture(
            tool,
            &[
                "from-html",
                &path.to_string_lossy(),
                "-o",
                &converted.to_string_lossy(),
            ],
        )?;
        let log = read_json(&converted)?;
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

fn names_of(log: &Value) -> Vec<String> {
    log.get("name")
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
    fs::write(&path, text).map_err(|e| format!("{}: {e}", path.display()))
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
        println!("{}", serde_json::to_string(&v).unwrap_or_default());
    } else if let Some(s) = v.get("message").and_then(|x| x.as_str()) {
        println!("{s}");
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

    let reviewer = find_reviewer(reviewer_arg.as_deref()).ok_or("mjai-reviewer not found")?;
    let akochan = find_akochan(akochan_arg.as_deref()).ok_or("akochan not found")?;
    let tactics = find_tactics(tactics_arg.as_deref()).ok_or("tactics.json not found")?;
    let import = find_mr_import(import_arg.as_deref());

    let mut done = 0;
    let mut cached = 0;
    let mut errors = 0;
    let mut needs = 0;
    for path in inputs {
        emit(json_mode, json!({"event":"start","file":path.to_string_lossy()}));
        let source = match prepare_source(&path, import.as_deref(), &lib) {
            Ok(s) => s,
            Err(e) => {
                errors += 1;
                emit(json_mode, json!({"event":"file","file":path.to_string_lossy(),"status":"error","error":e}));
                continue;
            }
        };
        let log = match log_value(&source.log_path) {
            Ok(v) => v,
            Err(e) => {
                errors += 1;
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
            needs += 1;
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
                cached += 1;
                done += 1;
                emit(json_mode, json!({
                    "event":"file","file":path.to_string_lossy(),"status":"cached",
                    "key":key,"report":report_path.to_string_lossy(),
                    "summary":game.get("summary")
                }));
                continue;
            }
        }

        let report_path = lib.join("reports").join(format!("{key}.json"));
        let report_str = report_path.to_string_lossy().to_string();
        let log_str = source.log_path.to_string_lossy().to_string();
        let mut cmd = Command::new(&reviewer);
        cmd.args([
            "-e", "akochan", "-i", &log_str, "-a", &player.to_string(),
            "--akochan-dir", &akochan.to_string_lossy(),
            "--json", "-o", &report_str, "--no-open",
        ]);
        cmd.args(["--akochan-tactics", &tactics.to_string_lossy()]);        if !filter.is_empty() {
            cmd.args(["-k", &filter]);
        }
        cmd.env("OMP_NUM_THREADS", threads.to_string());
        cmd.stdout(Stdio::null());
        cmd.stderr(if json_mode { Stdio::null() } else { Stdio::inherit() });
        emit(json_mode, json!({
            "event":"file","file":path.to_string_lossy(),"status":"reviewing",
            "player":player,"key":key
        }));
        let status = cmd.status().map_err(|e| format!("reviewer: {e}"))?;
        if !status.success() {
            errors += 1;
            emit(json_mode, json!({"event":"file","file":path.to_string_lossy(),"status":"error","error":"reviewer failed"}));
            continue;
        }
        let report = match read_json(&report_path) {
            Ok(v) => v,
            Err(e) => {
                errors += 1;
                emit(json_mode, json!({"event":"file","file":path.to_string_lossy(),"status":"error","error":e}));
                continue;
            }
        };
        let name = if !nick.is_empty() {
            nick.clone()
        } else {
            source.names.get(player as usize).cloned().unwrap_or_default()
        };
        let mut game = extract_metrics(&report, player, &name, &source, &filter);
        if let Err(e) = save_game(&lib, &key, &mut game, &report_path) {
            errors += 1;
            emit(json_mode, json!({"event":"file","file":path.to_string_lossy(),"status":"error","error":e}));
            continue;
        }
        done += 1;
        emit(json_mode, json!({
            "event":"file","file":path.to_string_lossy(),"status":"reviewed",
            "key":key,"report":report_str,"summary":game.get("summary")
        }));
    }
    emit(json_mode, json!({
        "event":"summary","done":done,"cached":cached,
        "errors":errors,"needs_player":needs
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

fn cmd_stats(args: &[String]) -> Result<(), String> {
    let mut lib_arg = None;
    let mut json_mode = false;
    let mut nick = String::new();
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
    for g in &games {
        total_games += 1;
        let s = &g["summary"];
        total_decisions += s["total"].as_i64().unwrap_or(0);
        agree += s["agree"].as_i64().unwrap_or(0);
        disagree += s["disagree"].as_i64().unwrap_or(0);
        rating_sum += s["rating"].as_f64().unwrap_or(0.0);
        ev_loss += s["ev_loss_total"].as_f64().unwrap_or(0.0);
        if let Some(arr) = g.get("by_kyoku").and_then(|v| v.as_array()) {
            for k in arr {
                let key = k["kyoku"].as_i64().unwrap_or(0);
                let e = by_kyoku.entry(key).or_insert((0, 0, 0, 0.0));
                e.0 += k["entries"].as_i64().unwrap_or(0);
                e.1 += k["agree"].as_i64().unwrap_or(0);
                e.2 += k["disagree"].as_i64().unwrap_or(0);
                e.3 += k["ev_loss"].as_f64().unwrap_or(0.0);
            }
        }
    }
    let by_kyoku_json: Vec<Value> = by_kyoku
        .into_iter()
        .map(|(k, (t, a, d, l))| json!({"kyoku": k, "entries": t, "agree": a, "disagree": d, "ev_loss": round3(l)}))
        .collect();
    let summary = json!({
        "games": total_games,
        "decisions": total_decisions,
        "rating_avg": round3(if total_games > 0 { rating_sum / total_games as f64 } else { 0.0 }),
        "match_pct": round3(if total_decisions > 0 { agree as f64 * 100.0 / total_decisions as f64 } else { 0.0 }),
        "error_pct": round3(if total_decisions > 0 { disagree as f64 * 100.0 / total_decisions as f64 } else { 0.0 }),
        "ev_loss_total": round3(ev_loss),
        "ev_loss_avg": round3(if total_decisions > 0 { ev_loss / total_decisions as f64 } else { 0.0 }),
    });
    if json_mode {
        let light: Vec<Value> = games
            .iter()
            .map(|g| {
                json!({
                    "cache_key": g.get("cache_key"),
                    "played_at": g.get("played_at"),
                    "rule": g.get("rule"),
                    "player": g.get("player"),
                    "partial": g.get("partial"),
                    "summary": g.get("summary"),
                    "source": g.get("source"),
                    "by_kyoku": g.get("by_kyoku"),
                })
            })
            .collect();
        println!("{}", serde_json::to_string(&json!({
            "summary": summary, "games": light, "by_kyoku": by_kyoku_json
        })).unwrap_or_default());
    } else {
        println!("{}", serde_json::to_string_pretty(&summary).unwrap_or_default());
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
    eprintln!("  mr-batch add [--name NICK] [--player N] [--kyoku LIST] [--force] [--json] FILES/DIRS...");
    eprintln!("  mr-batch adopt --log LOG --report REPORT --player N [--kyoku LIST]");
    eprintln!("  mr-batch check --log LOG --player N [--kyoku LIST]");
    eprintln!("  mr-batch list [--json]");
    eprintln!("  mr-batch stats [--name NICK] [--json]");
}

fn main() {
    let args: Vec<String> = env::args().skip(1).collect();
    if args.is_empty() {
        usage();
        std::process::exit(2);
    }
    let res = match args[0].as_str() {
        "add" => cmd_add(&args[1..]),
        "adopt" => cmd_adopt(&args[1..]),
        "check" => cmd_check(&args[1..]),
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
