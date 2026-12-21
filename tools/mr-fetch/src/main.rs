mod converter;
mod md5;
mod pb;
mod ws;

use std::env;
use std::fs;
use std::path::PathBuf;

fn env_nonempty(name: &str) -> Option<String> {
    env::var(name).ok().filter(|v| !v.trim().is_empty())
}

fn default_library() -> PathBuf {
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

fn config_dir() -> PathBuf {
    if let Ok(v) = env::var("LOCALAPPDATA") {
        return PathBuf::from(v).join("mahjong-reviewer");
    }
    if let Ok(v) = env::var("HOME") {
        return PathBuf::from(v).join(".local/share/mahjong-reviewer");
    }
    PathBuf::from(".")
}

fn clean_token(s: &str) -> String {
    // Tokens are copied from DevTools and can pick up invisible characters
    // (BOM, zero-width spaces, line breaks). Keep only ASCII token characters.
    s.chars()
        .filter(|c| c.is_ascii_alphanumeric() || *c == '-' || *c == '_')
        .collect()
}

fn read_token(path_arg: Option<&str>) -> Result<String, String> {
    if let Some(p) = path_arg {
        let s = fs::read_to_string(p).map_err(|e| format!("{p}: {e}"))?;
        return Ok(clean_token(&s));
    }
    if let Some(t) = env_nonempty("MR_MAJSOUL_TOKEN") {
        return Ok(clean_token(&t));
    }
    let p = config_dir().join("majsoul-token.txt");
    let s = fs::read_to_string(&p)
        .map_err(|e| format!("не удалось прочитать токен {}: {e}", p.display()))?;
    let t = clean_token(&s);
    if t.is_empty() {
        return Err(format!("пустой токен в {}", p.display()));
    }
    Ok(t)
}

fn read_uid(args_uid: Option<&str>) -> Result<String, String> {
    if let Some(u) = args_uid {
        return Ok(u.trim().to_string());
    }
    if let Some(t) = env_nonempty("MR_MAJSOUL_UID") {
        return Ok(t.trim().to_string());
    }
    let p = config_dir().join("majsoul-uid.txt");
    if let Ok(s) = fs::read_to_string(&p) {
        let u = clean_token(&s);
        if !u.is_empty() {
            return Ok(u);
        }
    }
    Err(format!(
        "не указан Yostar UID (положите его в {} или задайте --uid)",
        p.display()
    ))
}

fn read_device(device_arg: Option<&str>) -> Result<String, String> {
    if let Some(d) = device_arg {
        return Ok(d.trim().to_string());
    }
    if let Some(t) = env_nonempty("MR_MAJSOUL_DEVICE") {
        return Ok(t.trim().to_string());
    }
    let p = config_dir().join("majsoul-device.txt");
    if let Ok(s) = fs::read_to_string(&p) {
        let d = clean_token(&s);
        if !d.is_empty() {
            return Ok(d);
        }
    }
    Err(format!(
        "не указан DeviceID (положите его в {} или задайте --device)",
        p.display()
    ))
}

fn extract_uuid(input: &str) -> Option<String> {
    let s = input.trim();
    if s.is_empty() {
        return None;
    }
    if let Some(pos) = s.find("paipu=") {
        let rest = &s[pos + 6..];
        let end = rest
            .find(|c: char| c == '&' || c == '#' || c.is_whitespace() || c == '"' || c == '\'')
            .unwrap_or(rest.len());
        let val = &rest[..end];
        let uuid = val.split('_').next().unwrap_or(val);
        return if uuid.is_empty() { None } else { Some(uuid.to_string()) };
    }
    // Raw UUID (e.g. 261220-d28d2f02-...).
    if s.len() >= 20 && s.chars().all(|c| c.is_ascii_alphanumeric() || c == '-') && s.contains('-') {
        return Some(s.to_string());
    }
    None
}

fn collect_inputs(args: &[String]) -> Result<Vec<String>, String> {
    let mut out = Vec::new();
    for a in args {
        let p = PathBuf::from(a);
        if p.is_file() {
            let text = fs::read_to_string(&p).map_err(|e| format!("{}: {e}", p.display()))?;
            for line in text.lines() {
                if let Some(uuid) = extract_uuid(line) {
                    out.push(uuid);
                }
            }
        } else if let Some(uuid) = extract_uuid(a) {
            out.push(uuid);
        } else {
            return Err(format!("не удалось разобрать ссылку/ID: {a}"));
        }
    }
    out.dedup();
    Ok(out)
}

fn login_gateway(token: &str, uid: &str, device: &str) -> Result<ws::Gateway, String> {
    let mut errors = Vec::new();
    for host in ws::default_gateways() {
        match ws::Gateway::connect(host) {
            Ok(mut gw) => match gw.login(token, uid, device) {
                Ok(()) => return Ok(gw),
                Err(e) => errors.push(format!("{host}: {e}")),
            },
            Err(e) => errors.push(format!("{host}: {e}")),
        }
    }
    Err(format!(
        "не удалось подключиться к Mahjong Soul: {}",
        errors.join("; ")
    ))
}

fn run_majsoul(args: &[String]) -> Result<(), String> {
    let mut token_arg: Option<String> = None;
    let mut uid_arg: Option<String> = None;
    let mut device_arg: Option<String> = None;
    let mut out_arg: Option<String> = None;
    let mut library_arg: Option<String> = None;
    let mut list_mode = false;
    let mut json_mode = false;
    let mut count: usize = 20;
    let mut inputs: Vec<String> = Vec::new();
    let mut i = 0;
    while i < args.len() {
        match args[i].as_str() {
            "--token" | "--token-file" if i + 1 < args.len() => {
                token_arg = Some(args[i + 1].clone());
                i += 2;
            }
            "--uid" if i + 1 < args.len() => {
                uid_arg = Some(args[i + 1].clone());
                i += 2;
            }
            "--device" if i + 1 < args.len() => {
                device_arg = Some(args[i + 1].clone());
                i += 2;
            }
            "--out" | "-o" if i + 1 < args.len() => {
                out_arg = Some(args[i + 1].clone());
                i += 2;
            }
            "--library" if i + 1 < args.len() => {
                library_arg = Some(args[i + 1].clone());
                i += 2;
            }
            "--list" => {
                list_mode = true;
                i += 1;
            }
            "--json" => {
                json_mode = true;
                i += 1;
            }
            "--count" if i + 1 < args.len() => {
                count = args[i + 1].parse().unwrap_or(20);
                i += 2;
            }
            a if a.starts_with('-') => return Err(format!("unknown option {a}")),
            _ => {
                inputs.push(args[i].clone());
                i += 1;
            }
        }
    }
    let token = read_token(token_arg.as_deref())?;
    let uid = read_uid(uid_arg.as_deref())?;
    let device = read_device(device_arg.as_deref())?;
    let mut gw = login_gateway(&token, &uid, &device)?;

    if list_mode {
        let list = gw.fetch_own_record_list(count)?;
        for (uuid, start, end, mode) in list {
            let date = converter::format_timestamp(end);
            println!("{uuid}\t{date}\tmode={mode}\t{start}");
        }
        return Ok(());
    }

    let uuids = collect_inputs(&inputs)?;
    if uuids.is_empty() {
        return Err("укажите ссылку/UUID реплея или файл со ссылками".into());
    }
    let lib = library_arg.map(PathBuf::from).unwrap_or_else(default_library);
    let logs_dir = lib.join("logs");
    fs::create_dir_all(&logs_dir).map_err(|e| e.to_string())?;
    let mut failures = 0;
    let mut saved = 0;
    if json_mode {
        println!(
            "{}",
            serde_json::json!({"event":"start","total": uuids.len()})
        );
    }
    for (idx, uuid) in uuids.iter().enumerate() {
        if idx > 0 {
            std::thread::sleep(std::time::Duration::from_millis(900));
        }
        let (head, body) = match gw.fetch_game_record(uuid) {
            Ok(v) => v,
            Err(e) => {
                failures += 1;
                if json_mode {
                    println!(
                        "{}",
                        serde_json::json!({"event":"error","uuid": uuid, "error": e})
                    );
                } else {
                    eprintln!("{uuid}: {e}");
                }
                continue;
            }
        };
        let converted = match converter::convert(&head, &body) {
            Ok(v) => v,
            Err(e) => {
                failures += 1;
                if json_mode {
                    println!(
                        "{}",
                        serde_json::json!({"event":"error","uuid": uuid, "error": e})
                    );
                } else {
                    eprintln!("{uuid}: {e}");
                }
                continue;
            }
        };
        let path = if uuids.len() == 1 {
            if let Some(o) = &out_arg {
                PathBuf::from(o)
            } else {
                logs_dir.join(format!("majsoul-{uuid}.tenhou.json"))
            }
        } else {
            logs_dir.join(format!("majsoul-{uuid}.tenhou.json"))
        };
        if let Some(parent) = path.parent() {
            if !parent.as_os_str().is_empty() {
                let _ = fs::create_dir_all(parent);
            }
        }
        let text = serde_json::to_string_pretty(&converted).map_err(|e| e.to_string())?;
        fs::write(&path, text).map_err(|e| format!("{}: {e}", path.display()))?;
        let rounds = converted["log"].as_array().map(|a| a.len()).unwrap_or(0);
        saved += 1;
        if json_mode {
            println!(
                "{}",
                serde_json::json!({
                    "event":"saved","file": path.to_string_lossy(),
                    "uuid": uuid, "rounds": rounds
                })
            );
        } else {
            println!("{} ({} раздач)", path.display(), rounds);
        }
    }
    if json_mode {
        println!(
            "{}",
            serde_json::json!({
                "event":"summary","total": uuids.len(),
                "saved": saved, "errors": failures
            })
        );
    }
    if failures > 0 {
        return Err(format!("не удалось скачать {failures} из {}", uuids.len()));
    }
    Ok(())
}

fn usage() {
    eprintln!("usage:");
    eprintln!("  mr-fetch majsoul [--token FILE] [--uid UID] [--out FILE] [--library DIR] URL|UUID|FILE...");
    eprintln!("  mr-fetch majsoul --list [--count N]");
}

fn main() {
    let args: Vec<String> = env::args().skip(1).collect();
    if args.is_empty() || args[0] != "majsoul" {
        usage();
        std::process::exit(2);
    }
    if let Err(e) = run_majsoul(&args[1..]) {
        eprintln!("mr-fetch: {e}");
        std::process::exit(1);
    }
}
