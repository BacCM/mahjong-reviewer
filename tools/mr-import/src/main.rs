use serde_json::Value;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::ExitCode;

fn html_unescape(s: &str) -> String {
    s.replace("&quot;", "\"")
        .replace("&#34;", "\"")
        .replace("&#39;", "'")
        .replace("&apos;", "'")
        .replace("&lt;", "<")
        .replace("&gt;", ">")
        .replace("&amp;", "&")
}

struct Frame {
    tw: u8,
    json: String,
}

fn extract_frames(html: &str) -> Vec<Frame> {
    let marker = "https://tenhou.net/5/?tw=";
    let mut frames = Vec::new();
    let mut pos = 0usize;
    while let Some(rel) = html[pos..].find(marker) {
        let start = pos + rel;
        let tw_start = start + marker.len();
        let mut tw_end = tw_start;
        let bytes = html.as_bytes();
        while tw_end < bytes.len() && bytes[tw_end].is_ascii_digit() {
            tw_end += 1;
        }
        let tw: u8 = html[tw_start..tw_end].parse().unwrap_or(0);
        let Some(jrel) = html[start..].find("#json=") else {
            break;
        };
        let json_start = start + jrel + "#json=".len();
        let rest = &html[json_start..];
        let end_rel = rest
            .find("' class=tenhou")
            .or_else(|| rest.find("' frameborder"))
            .or_else(|| rest.find("'></iframe>"))
            .or_else(|| rest.find('\''))
            .or_else(|| rest.find("\" class=tenhou"));
        let Some(end_rel) = end_rel else {
            break;
        };
        let raw = &html[json_start..json_start + end_rel];
        frames.push(Frame {
            tw,
            json: html_unescape(raw),
        });
        pos = json_start + end_rel + 1;
    }
    frames
}

fn read_text(path: &Path) -> Result<String, String> {
    fs::read_to_string(path).map_err(|e| format!("cannot read {}: {e}", path.display()))
}

fn json_kind(path: &Path, text: &str) -> Result<Value, String> {
    let trimmed = text.trim_start();
    if trimmed.starts_with('{') {
        if let Ok(v) = serde_json::from_str::<Value>(trimmed) {
            if v.get("review").is_some() {
                return Ok(serde_json::json!({"kind": "report"}));
            }
            if v.get("log").is_some() {
                let names = v
                    .get("name")
                    .and_then(|n| n.as_array())
                    .map(|a| a.iter().filter_map(|x| x.as_str()).collect::<Vec<_>>())
                    .unwrap_or_default();
                let kyokus = v
                    .get("log")
                    .and_then(|l| l.as_array())
                    .map(|l| l.len())
                    .unwrap_or(0);
                let rule = v
                    .get("rule")
                    .and_then(|r| r.get("disp"))
                    .and_then(|d| d.as_str())
                    .unwrap_or("");
                return Ok(serde_json::json!({
                    "kind": "tenhou6",
                    "names": names,
                    "kyokus": kyokus,
                    "rule": rule,
                }));
            }
        }
    }
    if text.contains("<html") || text.contains("<!doctype html") || text.contains("<!DOCTYPE html") {
        let frames = extract_frames(text);
        if frames.is_empty() {
            return Ok(serde_json::json!({
                "kind": "html",
                "frames": 0,
                "error": "no tenhou.net/5 iframe found (--without-log-viewer?)",
            }));
        }
        let first: Value = serde_json::from_str(&frames[0].json)
            .map_err(|e| format!("cannot parse embedded JSON: {e}"))?;
        let names = first
            .get("name")
            .and_then(|n| n.as_array())
            .map(|a| a.iter().filter_map(|x| x.as_str()).collect::<Vec<_>>())
            .unwrap_or_default();
        let rule = first
            .get("rule")
            .and_then(|r| r.get("disp"))
            .and_then(|d| d.as_str())
            .unwrap_or("");
        let mut kyokus = 0usize;
        for f in &frames {
            if let Ok(v) = serde_json::from_str::<Value>(&f.json) {
                kyokus += v
                    .get("log")
                    .and_then(|l| l.as_array())
                    .map(|l| l.len())
                    .unwrap_or(0);
            }
        }
        return Ok(serde_json::json!({
            "kind": "html",
            "frames": frames.len(),
            "player_id": frames[0].tw,
            "names": names,
            "kyokus": kyokus,
            "rule": rule,
        }));
    }
    let first_line = text.lines().next().unwrap_or("");
    if first_line.contains("\"type\"") && first_line.contains("start_game") {
        let mut names: Vec<String> = Vec::new();
        let mut kyokus = 0usize;
        let mut kyoku_first = 0;
        let mut aka_flag = false;
        for line in text.lines() {
            let line = line.trim();
            if line.is_empty() {
                continue;
            }
            let Ok(v) = serde_json::from_str::<Value>(line) else {
                continue;
            };
            match v.get("type").and_then(|t| t.as_str()) {
                Some("start_game") => {
                    if let Some(a) = v.get("names").and_then(|n| n.as_array()) {
                        names = a
                            .iter()
                            .filter_map(|x| x.as_str().map(str::to_owned))
                            .collect();
                    }
                    kyoku_first = v.get("kyoku_first").and_then(|x| x.as_i64()).unwrap_or(0);
                    aka_flag = v.get("aka_flag").and_then(|x| x.as_bool()).unwrap_or(false);
                }
                Some("start_kyoku") => kyokus += 1,
                _ => {}
            }
        }
        let paired = paired_tenhou_path(path);
        return Ok(serde_json::json!({
            "kind": "mjai",
            "names": names,
            "kyokus": kyokus,
            "kyoku_first": kyoku_first,
            "aka_flag": aka_flag,
            "paired_tenhou": paired.map(|p| p.to_string_lossy().to_string()),
        }));
    }
    Ok(serde_json::json!({"kind": "unknown"}))
}

fn paired_tenhou_path(path: &Path) -> Option<PathBuf> {
    let name = path.file_name()?.to_string_lossy();
    let base = name
        .strip_suffix(".mjai.jsonl")
        .or_else(|| name.strip_suffix(".jsonl"))?;
    let candidate = path.with_file_name(format!("{base}.tenhou.json"));
    candidate.exists().then_some(candidate)
}

fn from_html(path: &Path, out: Option<&Path>) -> Result<(), String> {
    let text = read_text(path)?;
    let frames = extract_frames(&text);
    if frames.is_empty() {
        return Err("в HTML не найден iframe tenhou.net/5 (отчёт без лога?)".into());
    }
    let mut values = Vec::new();
    for f in &frames {
        let v: Value = serde_json::from_str(&f.json)
            .map_err(|e| format!("ошибка JSON во встроенном логе: {e}"))?;
        values.push(v);
    }
    let mut base = values[0].clone();
    let mut logs: Vec<Value> = Vec::new();
    let full_log = values
        .iter()
        .find(|v| v.get("log").and_then(|l| l.as_array()).map(|a| a.len()).unwrap_or(0) > 1);
    if let Some(full) = full_log {
        logs = full
            .get("log")
            .and_then(|l| l.as_array())
            .cloned()
            .unwrap_or_default();
    } else {
        for v in &values {
            if let Some(arr) = v.get("log").and_then(|l| l.as_array()) {
                logs.extend(arr.iter().cloned());
            }
        }
    }
    if logs.is_empty() {
        return Err("во встроенном логе нет раздач".into());
    }
    base["log"] = Value::Array(logs);
    let json = serde_json::to_string(&base).map_err(|e| e.to_string())?;
    if let Some(out) = out {
        if let Some(parent) = out.parent() {
            fs::create_dir_all(parent).map_err(|e| e.to_string())?;
        }
        fs::write(out, json).map_err(|e| format!("cannot write {}: {e}", out.display()))?;
    } else {
        println!("{json}");
    }
    Ok(())
}

fn usage() {
    eprintln!("usage:");
    eprintln!("  mr-import info FILE");
    eprintln!("  mr-import from-html FILE [-o OUT]");
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args.len() < 2 {
        usage();
        return ExitCode::from(2);
    }
    let cmd = &args[0];
    let file = Path::new(&args[1]);
    let result = match cmd.as_str() {
        "info" => read_text(file).and_then(|t| json_kind(file, &t)).and_then(|v| {
            println!("{}", serde_json::to_string(&v).unwrap_or_default());
            Ok(())
        }),
        "from-html" => {
            let out = args
                .iter()
                .position(|a| a == "-o")
                .and_then(|i| args.get(i + 1))
                .map(PathBuf::from);
            from_html(file, out.as_deref())
        }
        _ => {
            usage();
            return ExitCode::from(2);
        }
    };
    match result {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("mr-import: {e}");
            ExitCode::from(1)
        }
    }
}
