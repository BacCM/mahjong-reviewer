mod converter;
mod md5;
mod pb;
mod ws;

use serde_json::json;
use std::env;
use std::fs;
use std::io::Write;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{SystemTime, UNIX_EPOCH};

static JSON_MODE: AtomicBool = AtomicBool::new(false);

pub fn emit_json(v: serde_json::Value) {
    let stdout = std::io::stdout();
    let mut out = stdout.lock();
    let _ = writeln!(out, "{}", serde_json::to_string(&v).unwrap_or_default());
    let _ = out.flush();
}

pub fn log_stage(stage: &str, msg: &str) {
    if JSON_MODE.load(Ordering::Relaxed) {
        emit_json(json!({"event":"log","stage":stage,"message":msg}));
    } else {
        eprintln!("[{stage}] {msg}");
    }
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

fn default_library() -> PathBuf {
    if let Some(v) = env_nonempty("MR_LIBRARY") {
        return PathBuf::from(v);
    }
    home_root().join("library")
}

fn config_dir() -> PathBuf {
    let d = home_root();
    let _ = fs::create_dir_all(&d);
    d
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

fn clean_secret(s: &str) -> String {
    s.trim()
        .trim_start_matches('\u{feff}')
        .trim()
        .trim_matches('"')
        .trim_matches('\'')
        .to_string()
}

fn read_amae_token(arg: Option<&str>) -> String {
    if let Some(t) = arg {
        return clean_secret(t);
    }
    if let Some(t) = env_nonempty("MR_AMAE_TOKEN") {
        return clean_secret(&t);
    }
    for name in ["amae-token.txt", "amae_token.txt"] {
        let p = config_dir().join(name);
        if let Ok(s) = fs::read_to_string(&p) {
            let t = clean_secret(&s);
            if !t.is_empty() {
                return t;
            }
        }
    }
    String::new()
}

fn amae_player_uuids(
    player_id: &str,
    token: &str,
    limit: usize,
) -> Result<Vec<String>, (Vec<String>, String)> {
    let mirrors = [
        "5-data.amae-koromo.com",
        "1.data.amae-koromo.com",
        "2.data.amae-koromo.com",
        "4-data.amae-koromo.com",
    ];
    let now_ms = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_millis() as u64)
        .unwrap_or(0);
    let earliest_ms: u64 = 1_262_304_000_000;
    let mut end_ms = now_ms;
    let mut uuids: Vec<String> = Vec::new();
    let mut pages = 0usize;
    log_stage("amae", &format!("Запрос списка игр игрока {player_id}…"));
    while uuids.len() < limit && end_ms > earliest_ms && pages < 100 {
        pages += 1;
        log_stage("amae", &format!("Страница {pages}…"));
        let path = format!(
            "/api/v2/pl4/player_records/{player_id}/{end_ms}/{earliest_ms}?limit=100&mode=8.9.11.12.15.16.501.502&descending=true"
        );
        let mut headers: Vec<(&str, String)> = vec![
            ("User-Agent", "Mozilla/5.0 (Windows NT 10.0; Win64; x64)".into()),
            ("Accept", "application/json".into()),
            ("Origin", "https://amae-koromo.sapk.ch".into()),
            ("Referer", "https://amae-koromo.sapk.ch/".into()),
        ];
        if !token.is_empty() {
            headers.push(("Authorization", format!("Bearer {token}")));
        }
        let mut last_err = String::new();
        let mut body_opt: Option<String> = None;
        for host in mirrors {
            match ws::https_get(host, &path, &headers) {
                Ok((status, body)) => {
                    if status == 200 {
                        body_opt = Some(body);
                        break;
                    }
                    if body.contains("x-cap-token-required") || status == 429 {
                        log_stage("amae", "HTTP 429: требуется CAP-токен amae-koromo");
                        return Err((
                            uuids,
                            "amae-koromo требует CAP-токен (HTTP 429). Откройте страницу игрока \
                             в браузере и скопируйте заголовок Authorization: Bearer … из запроса \
                             player_records в amae-token.txt, либо используйте userscript."
                                .into(),
                        ));
                    }
                    last_err = format!("{host}: HTTP {status}");
                    if status >= 500 || status == 0 {
                        continue;
                    }
                    break;
                }
                Err(e) => {
                    last_err = format!("{host}: {e}");
                    continue;
                }
            }
        }
        let Some(body) = body_opt else {
            return Err((uuids, format!("amae-koromo недоступен: {last_err}")));
        };
        let arr: serde_json::Value = match serde_json::from_str(&body) {
            Ok(v) => v,
            Err(e) => return Err((uuids, format!("amae-koromo json: {e}"))),
        };
        let Some(items) = arr.as_array() else {
            return Err((uuids, "amae-koromo: неожиданный ответ".into()));
        };
        if items.is_empty() {
            break;
        }
        let mut last_start: Option<u64> = None;
        for item in items {
            if let Some(u) = item.get("uuid").and_then(|v| v.as_str()) {
                let u = u.to_lowercase();
                if !u.is_empty() && !uuids.iter().any(|x| x == &u) {
                    uuids.push(u);
                    if uuids.len() >= limit {
                        break;
                    }
                }
            }
            if let Some(st) = item.get("startTime").and_then(|v| v.as_u64()) {
                last_start = Some(match last_start {
                    Some(prev) => prev.min(st),
                    None => st,
                });
            }
        }
        log_stage(
            "amae",
            &format!(
                "Страница {pages}: записей — {}, всего игр — {}",
                items.len(),
                uuids.len()
            ),
        );
        if uuids.len() >= limit {
            break;
        }
        let Some(st) = last_start else { break };
        // amae returns startTime in seconds; tolerate millisecond timestamps too.
        let st_ms = if st > 100_000_000_000 {
            st
        } else {
            st.saturating_mul(1000)
        };
        let next_end = st_ms.saturating_sub(1);
        if next_end >= end_ms {
            break;
        }
        end_ms = next_end;
        // The API may return fewer than 100 records per page (e.g. 15), so an
        // incomplete page does not mean the end of the history. Continue by
        // cursor until the requested count is collected or a page is empty.
        std::thread::sleep(std::time::Duration::from_millis(400));
    }
    Ok(uuids)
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

fn emit_warning(msg: &str) {
    if JSON_MODE.load(Ordering::Relaxed) {
        emit_json(json!({"event":"warning","message":msg}));
    } else {
        eprintln!("[warning] {msg}");
    }
}

fn append_uuids_from_file(
    path: &Path,
    limit: Option<usize>,
    uuids: &mut Vec<String>,
) -> usize {
    let Ok(text) = fs::read_to_string(path) else {
        return 0;
    };
    let before = uuids.len();
    for line in text.lines() {
        if let Some(limit) = limit {
            if uuids.len() - before >= limit {
                break;
            }
        }
        if let Some(u) = extract_uuid(line) {
            if !uuids.iter().any(|x| x == &u) {
                uuids.push(u);
            }
        }
    }
    uuids.len() - before
}

fn supplement_from_downloads(
    uuids: &mut Vec<String>,
    remaining: usize,
) -> (Vec<String>, Option<String>) {
    let downloads = home_root().join("downloads");
    let mut parts: Vec<String> = Vec::new();
    let mut stale_warning: Option<String> = None;
    let before = uuids.len();

    let games_path = downloads.join("amae-games.txt");
    let from_games = append_uuids_from_file(&games_path, Some(remaining), uuids);
    if from_games > 0 {
        let age = file_age_minutes(&games_path).unwrap_or(0);
        if age >= 15 {
            parts.push(format!(
                "{} ({} игр, обновлён {} мин назад)",
                games_path.display(),
                from_games,
                age
            ));
            stale_warning = Some(format!(
                "Список {} устарел (обновлён {} мин назад). Новые игры могли не попасть: откройте страницу amae-koromo с обновлённым userscript, чтобы обновить список.",
                games_path.display(),
                age
            ));
        } else {
            parts.push(format!(
                "{} ({} игр)",
                games_path.display(),
                from_games
            ));
        }
    }

    let left = remaining.saturating_sub(uuids.len() - before);
    let links_path = downloads.join("links.txt");
    let from_links = append_uuids_from_file(&links_path, Some(left), uuids);
    if from_links > 0 {
        parts.push(format!(
            "{} ({} ссылок)",
            links_path.display(),
            from_links
        ));
    }
    (parts, stale_warning)
}

fn file_age_minutes(path: &Path) -> Option<u64> {
    let modified = fs::metadata(path).ok()?.modified().ok()?;
    SystemTime::now()
        .duration_since(modified)
        .ok()
        .map(|d| d.as_secs() / 60)
}

fn amae_cache_path() -> PathBuf {
    home_root().join("downloads").join("amae-games.txt")
}

fn read_amae_cache(limit: usize, player_id: &str) -> Vec<String> {
    let path = amae_cache_path();
    let Ok(text) = fs::read_to_string(&path) else {
        return Vec::new();
    };
    for line in text.lines() {
        let t = line.trim();
        if let Some(rest) = t.strip_prefix("# player=") {
            if !player_id.is_empty() && rest.trim() != player_id.trim() {
                return Vec::new();
            }
            break;
        }
    }
    let mut out = Vec::new();
    for line in text.lines() {
        if let Some(u) = extract_uuid(line) {
            if !out.contains(&u) {
                out.push(u);
                if out.len() >= limit {
                    break;
                }
            }
        }
    }
    out
}

fn write_amae_cache(player_id: &str, uuids: &[String]) -> Result<(), String> {
    let path = amae_cache_path();
    if let Some(dir) = path.parent() {
        fs::create_dir_all(dir).map_err(|e| format!("{}: {e}", dir.display()))?;
    }
    let now = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_secs())
        .unwrap_or(0);
    let mut text = format!(
        "# amae-koromo UUID cache\n# player={}\n# updated={}\n",
        player_id, now
    );
    for u in uuids {
        text.push_str(u);
        text.push('\n');
    }
    let tmp = path.with_extension("txt.tmp");
    fs::write(&tmp, text).map_err(|e| format!("{}: {e}", tmp.display()))?;
    #[cfg(windows)]
    {
        let _ = fs::remove_file(&path);
    }
    fs::rename(&tmp, &path).map_err(|e| {
        let _ = fs::remove_file(&tmp);
        format!("{}: {e}", path.display())
    })
}

fn extract_uuid(input: &str) -> Option<String> {
    let s = input.trim();
    if s.is_empty() || s.starts_with('#') {
        return None;
    }
    if let Some(pos) = s.find("paipu=") {
        let rest = &s[pos + 6..];
        let end = rest
            .find(|c: char| c == '&' || c == '#' || c.is_whitespace() || c == '"' || c == '\'')
            .unwrap_or(rest.len());
        let val = &rest[..end];
        let uuid = val.split('_').next().unwrap_or(val);
        return if uuid.is_empty() { None } else { Some(uuid.to_lowercase()) };
    }
    // Raw UUID, optionally with the "_a<account>" suffix from shared links.
    let raw = s.split('_').next().unwrap_or(s);
    if raw.len() >= 20
        && raw.chars().all(|c| c.is_ascii_alphanumeric() || c == '-')
        && raw.contains('-')
    {
        return Some(raw.to_lowercase());
    }
    None
}

fn is_rate_limit_error(e: &str) -> bool {
    e.contains("fetchGameRecord error 540")
}

fn is_unavailable_error(e: &str) -> bool {
    e.contains("fetchGameRecord error 541")
}

fn unavailable_path() -> PathBuf {
    home_root().join("downloads").join("unavailable.txt")
}

fn read_unavailable() -> Vec<(String, String, u64)> {
    let Ok(text) = fs::read_to_string(unavailable_path()) else {
        return Vec::new();
    };
    let mut out = Vec::new();
    for line in text.lines() {
        let t = line.trim();
        if t.is_empty() || t.starts_with('#') {
            continue;
        }
        let mut parts = t.split_whitespace();
        let Some(uuid) = parts.next() else { continue };
        let code = parts.next().unwrap_or("541").to_string();
        let ts = parts.next().and_then(|s| s.parse().ok()).unwrap_or(0);
        // 540 is a temporary account rate limit, not an unavailable record:
        // ignore old entries created by previous versions.
        if code == "540" {
            continue;
        }
        if extract_uuid(uuid).is_some() {
            out.push((uuid.to_lowercase(), code, ts));
        }
    }
    out
}

fn write_unavailable(entries: &[(String, String, u64)]) -> Result<(), String> {
    let path = unavailable_path();
    if let Some(dir) = path.parent() {
        fs::create_dir_all(dir).map_err(|e| format!("{}: {e}", dir.display()))?;
    }
    let mut text = String::from(
        "# UUID list unavailable on server (fetchGameRecord 540/541)\n# uuid\tcode\tunix\n",
    );
    for (uuid, code, ts) in entries {
        text.push_str(&format!("{uuid}\t{code}\t{ts}\n"));
    }
    let tmp = path.with_extension("txt.tmp");
    fs::write(&tmp, text).map_err(|e| format!("{}: {e}", tmp.display()))?;
    #[cfg(windows)]
    {
        let _ = fs::remove_file(&path);
    }
    fs::rename(&tmp, &path).map_err(|e| {
        let _ = fs::remove_file(&tmp);
        format!("{}: {e}", path.display())
    })
}

fn mark_unavailable(uuid: &str, err: &str) {
    if is_rate_limit_error(err) {
        return;
    }
    let code = "541";
    let now = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_secs())
        .unwrap_or(0);
    let mut entries = read_unavailable();
    entries.retain(|(u, _, _)| u != uuid);
    entries.push((uuid.to_string(), code.to_string(), now));
    let _ = write_unavailable(&entries);
}

fn unmark_unavailable(uuid: &str) {
    let mut entries = read_unavailable();
    let before = entries.len();
    entries.retain(|(u, _, _)| u != uuid);
    if entries.len() != before {
        let _ = write_unavailable(&entries);
    }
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
    let mut uniq = Vec::new();
    for u in out {
        if !uniq.contains(&u) {
            uniq.push(u);
        }
    }
    Ok(uniq)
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

fn existing_rounds(path: &Path) -> Option<usize> {
    let text = fs::read_to_string(path).ok()?;
    let v: serde_json::Value = serde_json::from_str(&text).ok()?;
    let arr = v.get("log")?.as_array()?;
    if arr.is_empty() {
        None
    } else {
        Some(arr.len())
    }
}

fn run_majsoul(args: &[String]) -> Result<(), String> {
    let mut token_arg: Option<String> = None;
    let mut uid_arg: Option<String> = None;
    let mut device_arg: Option<String> = None;
    let mut out_arg: Option<String> = None;
    let mut library_arg: Option<String> = None;
    let mut list_mode = false;
    let mut json_mode = false;
    let mut force = false;
    let mut proxy_arg: Option<String> = None;
    let mut amae_player: Option<String> = None;
    let mut amae_token_arg: Option<String> = None;
    let mut refresh_amae = false;
    let mut recheck_unavailable = false;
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
            "--proxy" if i + 1 < args.len() => {
                proxy_arg = Some(args[i + 1].clone());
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
            "--force" => {
                force = true;
                i += 1;
            }
            "--count" if i + 1 < args.len() => {
                count = args[i + 1].parse().unwrap_or(20);
                i += 2;
            }
            "--amae-player" if i + 1 < args.len() => {
                amae_player = Some(args[i + 1].clone());
                i += 2;
            }
            "--amae-token" if i + 1 < args.len() => {
                amae_token_arg = Some(args[i + 1].clone());
                i += 2;
            }
            "--amae-token-file" if i + 1 < args.len() => {
                if let Ok(s) = fs::read_to_string(&args[i + 1]) {
                    amae_token_arg = Some(clean_secret(&s));
                }
                i += 2;
            }
            "--refresh-amae" => {
                refresh_amae = true;
                i += 1;
            }
            "--recheck-unavailable" => {
                recheck_unavailable = true;
                i += 1;
            }
            a if a.starts_with('-') => return Err(format!("unknown option {a}")),
            _ => {
                inputs.push(args[i].clone());
                i += 1;
            }
        }
    }
    if let Some(p) = proxy_arg {
        env::set_var("MR_PROXY", p);
    }

    if list_mode {
        let token = read_token(token_arg.as_deref())?;
        let uid = read_uid(uid_arg.as_deref())?;
        let device = read_device(device_arg.as_deref())?;
        let mut gw = login_gateway(&token, &uid, &device)?;
        let list = gw.fetch_own_record_list(count)?;
        for (uuid, start, end, mode) in list {
            let date = converter::format_timestamp(end);
            println!("{uuid}\t{date}\tmode={mode}\t{start}");
        }
        return Ok(());
    }

    let lib = library_arg.map(PathBuf::from).unwrap_or_else(default_library);
    let logs_dir = lib.join("logs");
    let mut uuids = collect_inputs(&inputs)?;
    let explicit_len = uuids.len();
    if let Some(pid) = &amae_player {
        let amae_token = read_amae_token(amae_token_arg.as_deref());
        let requested = count.max(1);
        let explicit = !uuids.is_empty();
        let cached = read_amae_cache(requested, pid.trim());
        let cache_path = amae_cache_path();
        let use_cache = !refresh_amae && !cached.is_empty();
        let mut api_error: Option<String> = None;
        if use_cache {
            let age = file_age_minutes(&cache_path).unwrap_or(0);
            let shown = if age >= 120 {
                format!("{} мин назад", age)
            } else if age >= 1 {
                format!("{} мин назад", age)
            } else {
                "только что".to_string()
            };
            let msg = format!(
                "Сохранённый список amae: {} игр (обновлён {}); amae не опрашивался",
                cached.len(),
                shown
            );
            if json_mode {
                emit_json(json!({
                    "event":"amae","player": pid, "games": cached.len(), "cached": true
                }));
                emit_json(json!({"event":"log","stage":"amae","message": msg}));
            } else {
                eprintln!("{msg}");
            }
            for u in cached {
                if !uuids.iter().any(|x| x == &u) {
                    uuids.push(u);
                }
            }
        } else {
            match amae_player_uuids(pid.trim(), &amae_token, requested) {
                Ok(from_amae) => {
                    let mut merged: Vec<String> = from_amae
                        .iter()
                        .map(|u| u.to_lowercase())
                        .collect();
                    for u in &cached {
                        if !merged.iter().any(|x| x == u) {
                            merged.push(u.clone());
                        }
                    }
                    if !merged.is_empty() {
                        if let Err(e) = write_amae_cache(pid.trim(), &merged) {
                            emit_warning(&format!("Не удалось сохранить список amae: {e}"));
                        }
                    }
                    if json_mode {
                        emit_json(json!({"event":"amae","player": pid, "games": from_amae.len()}));
                    } else {
                        eprintln!("amae-koromo: найдено игр — {}", from_amae.len());
                    }
                    for u in from_amae {
                        let u = u.to_lowercase();
                        if !uuids.iter().any(|x| x == &u) {
                            uuids.push(u);
                        }
                    }
                }
                Err((partial, e)) => {
                    let partial_lower: Vec<String> =
                        partial.iter().map(|u| u.to_lowercase()).collect();
                    let mut merged: Vec<String> = partial_lower.clone();
                    for u in &cached {
                        if !merged.iter().any(|x| x == u) {
                            merged.push(u.clone());
                        }
                    }
                    if !merged.is_empty() {
                        if let Err(we) = write_amae_cache(pid.trim(), &merged) {
                            emit_warning(&format!(
                                "Не удалось сохранить список amae: {we}"
                            ));
                        }
                    }
                    if !partial_lower.is_empty() {
                        let got = partial_lower.len();
                        for u in partial_lower {
                            if !uuids.iter().any(|x| x == &u) {
                                uuids.push(u);
                            }
                        }
                        emit_warning(&format!(
                            "amae-koromo вернул только {} игр из {}: {}",
                            got, requested, e
                        ));
                    }
                    if !cached.is_empty() {
                        let before = uuids.len();
                        for u in cached {
                            if !uuids.iter().any(|x| x == &u) {
                                uuids.push(u);
                            }
                        }
                        if uuids.len() > before {
                            emit_warning(&format!(
                                "amae-koromo недоступен ({}); используется сохранённый список ({} игр)",
                                if e.contains("429") || e.contains("CAP-токен") {
                                    "требует CAP-токен (HTTP 429)"
                                } else {
                                    "недоступен"
                                },
                                uuids.len() - before
                            ));
                        }
                    }
                    api_error = Some(e);
                }
            }
        }

        if let Some(e) = &api_error {
            let cap_error = e.contains("429") || e.contains("CAP-токен");
            if explicit {
                emit_warning(&format!(
                    "amae-koromo недоступен ({}); используются указанные ссылки ({})",
                    e,
                    uuids.len()
                ));
            } else {
                let remaining = requested.saturating_sub(uuids.len());
                let (parts, stale_warning) =
                    supplement_from_downloads(&mut uuids, remaining);
                if parts.is_empty() {
                    if uuids.is_empty() {
                        return Err(e.clone());
                    }
                } else {
                    emit_warning(&format!(
                        "amae-koromo {}; использован резервный список: {}",
                        if cap_error {
                            "требует CAP-токен (HTTP 429)"
                        } else {
                            "недоступен"
                        },
                        parts.join(" + ")
                    ));
                }
                if let Some(w) = stale_warning {
                    emit_warning(&w);
                }
            }
        } else if !explicit && !use_cache && uuids.len() < requested {
            let remaining = requested.saturating_sub(uuids.len());
            let (_parts, stale_warning) =
                supplement_from_downloads(&mut uuids, remaining);
            if let Some(w) = stale_warning {
                emit_warning(&w);
            }
        }

        if uuids.len() < requested {
            emit_warning(&format!(
                "Найдено {} игр из {} запрошенных: {}",
                uuids.len(),
                requested,
                if use_cache {
                    "в сохранённом списке amae меньше игр; отметьте «Обновить список amae» или обновите список через userscript"
                } else if api_error.is_some() {
                    "часть источников недоступна или в резервных списках меньше игр; обновите список amae-koromo через userscript и полистайте историю"
                } else {
                    "история amae-koromo закончилась или вернула меньше записей; обновите список через userscript, если игр должно быть больше"
                }
            ));
        }
    }
    if uuids.is_empty() {
        return Err(
            "укажите ссылку/UUID реплея, файл со ссылками или --amae-player".into(),
        );
    }
    fs::create_dir_all(&logs_dir).map_err(|e| e.to_string())?;

    if json_mode {
        emit_json(json!({"event":"start","total": uuids.len()}));
    }
    let mut gw: Option<ws::Gateway> = None;
    let mut failures = 0usize;
    let mut unavailable = 0usize;
    let mut unavailable_skipped = 0usize;
    let mut rate_limited = false;
    let mut rate_limit_error = String::new();
    let mut saved = 0usize;
    let mut skipped = 0usize;
    let mut network_count = 0usize;
    let unavailable_cache = if force || recheck_unavailable {
        Vec::new()
    } else {
        read_unavailable()
    };
    'uuids: for (idx, uuid) in uuids.iter().enumerate() {
        let path = if uuids.len() == 1 {
            if let Some(o) = &out_arg {
                PathBuf::from(o)
            } else {
                logs_dir.join(format!("majsoul-{uuid}.tenhou.json"))
            }
        } else {
            logs_dir.join(format!("majsoul-{uuid}.tenhou.json"))
        };
        if !force {
            if let Some(rounds) = existing_rounds(&path) {
                skipped += 1;
                if json_mode {
                    emit_json(json!({
                        "event":"skipped","uuid": uuid,"file": path.to_string_lossy(),
                        "rounds": rounds, "reason":"already_downloaded"
                    }));
                } else {
                    println!("{} ({} раздач, уже скачан)", path.display(), rounds);
                }
                log_stage("skip", &format!("Уже скачан: {uuid}"));
                continue;
            }
            if idx >= explicit_len {
                if let Some((cached_uuid, code, _ts)) = unavailable_cache
                    .iter()
                    .find(|(u, _, _)| u == uuid)
                {
                unavailable_skipped += 1;
                if json_mode {
                    emit_json(json!({
                        "event":"unavailable_cached","uuid": cached_uuid, "code": code
                    }));
                } else {
                    println!("{uuid}: пропущен (ранее недоступен на сервере, {code})");
                }
                continue;
                }
            }
        }
        if network_count > 0 {
            log_stage("pause", "Пауза 0.9 с");
            std::thread::sleep(std::time::Duration::from_millis(900));
        }
        if gw.is_none() {
            let token = read_token(token_arg.as_deref())?;
            let uid = read_uid(uid_arg.as_deref())?;
            let device = read_device(device_arg.as_deref())?;
            gw = Some(login_gateway(&token, &uid, &device)?);
        }
        if json_mode {
            emit_json(json!({
                "event":"downloading","uuid": uuid, "index": idx + 1, "total": uuids.len()
            }));
        }
        let (head, body) = match gw.as_mut().unwrap().fetch_game_record(uuid) {
            Ok(v) => v,
            Err(first_err) => {
                if is_rate_limit_error(&first_err) {
                    rate_limited = true;
                    rate_limit_error = first_err.clone();
                    if json_mode {
                        emit_json(json!({
                            "event":"rate_limit","uuid": uuid, "error": first_err
                        }));
                        emit_json(json!({
                            "event":"log","stage":"rate_limit",
                            "message": "Превышен лимит получения логов Mahjong Soul (540). Загрузка остановлена; повторите позже."
                        }));
                    } else {
                        eprintln!(
                            "{uuid}: превышен лимит получения логов Mahjong Soul (540); загрузка остановлена"
                        );
                    }
                    break 'uuids;
                }
                if is_unavailable_error(&first_err) {
                    unavailable += 1;
                    mark_unavailable(uuid, &first_err);
                    if json_mode {
                        emit_json(json!({
                            "event":"unavailable","uuid": uuid, "error": first_err
                        }));
                        emit_json(json!({
                            "event":"log","stage":"unavailable",
                            "message": format!("Недоступно на сервере: {uuid} ({first_err})")
                        }));
                    } else {
                        eprintln!("{uuid}: недоступно на сервере ({first_err})");
                    }
                    continue;
                }
                log_stage("retry", &format!("Повтор загрузки {uuid} через 1.2 с…"));
                std::thread::sleep(std::time::Duration::from_millis(1200));
                gw = None;
                let token = read_token(token_arg.as_deref())?;
                let uid = read_uid(uid_arg.as_deref())?;
                let device = read_device(device_arg.as_deref())?;
                gw = Some(login_gateway(&token, &uid, &device)?);
                match gw.as_mut().unwrap().fetch_game_record(uuid) {
                    Ok(v) => v,
                    Err(second_err) => {
                        if is_rate_limit_error(&second_err) {
                            rate_limited = true;
                            rate_limit_error = second_err.clone();
                            if json_mode {
                                emit_json(json!({
                                    "event":"rate_limit","uuid": uuid, "error": second_err
                                }));
                                emit_json(json!({
                                    "event":"log","stage":"rate_limit",
                                    "message": "Превышен лимит получения логов Mahjong Soul (540). Загрузка остановлена; повторите позже."
                                }));
                            } else {
                                eprintln!(
                                    "{uuid}: превышен лимит получения логов Mahjong Soul (540); загрузка остановлена"
                                );
                            }
                            break 'uuids;
                        }
                        if is_unavailable_error(&second_err) {
                            unavailable += 1;
                            mark_unavailable(uuid, &second_err);
                            if json_mode {
                                emit_json(json!({
                                    "event":"unavailable","uuid": uuid, "error": second_err
                                }));
                                emit_json(json!({
                                    "event":"log","stage":"unavailable",
                                    "message": format!("Недоступно на сервере: {uuid} ({second_err})")
                                }));
                            } else {
                                eprintln!("{uuid}: недоступно на сервере ({second_err})");
                            }
                            continue;
                        }
                        failures += 1;
                        let e = format!("{second_err} (повтор: {first_err})");
                        if json_mode {
                            emit_json(json!({"event":"error","uuid": uuid, "error": e}));
                        } else {
                            eprintln!("{uuid}: {e}");
                        }
                        continue;
                    }
                }
            }
        };
        log_stage("convert", "Конвертация в tenhou.net/6…");
        let converted = match converter::convert(&head, &body) {
            Ok(v) => v,
            Err(e) => {
                failures += 1;
                if json_mode {
                    emit_json(json!({"event":"error","uuid": uuid, "error": e}));
                } else {
                    eprintln!("{uuid}: {e}");
                }
                continue;
            }
        };
        if let Some(parent) = path.parent() {
            if !parent.as_os_str().is_empty() {
                let _ = fs::create_dir_all(parent);
            }
        }
        let text = serde_json::to_string_pretty(&converted).map_err(|e| e.to_string())?;
        if let Err(e) = fs::write(&path, text) {
            failures += 1;
            let msg = format!("{}: {e}", path.display());
            if json_mode {
                emit_json(json!({"event":"error","uuid": uuid, "error": msg}));
            } else {
                eprintln!("{uuid}: {msg}");
            }
            continue;
        }
        let rounds = converted["log"].as_array().map(|a| a.len()).unwrap_or(0);
        saved += 1;
        network_count += 1;
        unmark_unavailable(uuid);
        log_stage(
            "save",
            &format!("Сохранено: {} ({} раздач)", path.display(), rounds),
        );
        if json_mode {
            emit_json(json!({
                "event":"saved","file": path.to_string_lossy(),
                "uuid": uuid, "rounds": rounds
            }));
        } else {
            println!("{} ({} раздач)", path.display(), rounds);
        }
    }
    if json_mode {
        emit_json(json!({
            "event":"summary","total": uuids.len(),
            "saved": saved, "skipped": skipped, "errors": failures,
            "unavailable": unavailable,
            "unavailable_skipped": unavailable_skipped,
            "rate_limited": rate_limited,
            "rate_limit_error": rate_limit_error
        }));
    }
    if failures > 0 {
        return Err(format!("не удалось скачать {failures} из {}", uuids.len()));
    }
    Ok(())
}

fn usage() {
    eprintln!("usage:");
    eprintln!("  mr-fetch majsoul [--token FILE] [--uid UID] [--out FILE] [--library DIR] [--proxy URL] [--force] URL|UUID|FILE...");
    eprintln!("  mr-fetch majsoul --amae-player ID [--count N] [--refresh-amae] [--recheck-unavailable] [--amae-token TOKEN] [--library DIR]");
    eprintln!("  mr-fetch majsoul --list [--count N]");
}

fn main() {
    migrate_legacy_home();
    let args: Vec<String> = env::args().skip(1).collect();
    if args.is_empty() || args[0] != "majsoul" {
        usage();
        std::process::exit(2);
    }
    let json_mode = args.iter().any(|a| a == "--json");
    JSON_MODE.store(json_mode, Ordering::Relaxed);
    if let Err(e) = run_majsoul(&args[1..]) {
        if json_mode {
            emit_json(json!({"event":"error","error": e}));
        } else {
            eprintln!("mr-fetch: {e}");
        }
        std::process::exit(1);
    }
}
