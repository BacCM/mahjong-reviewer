use crate::md5;
use crate::pb;
use base64::Engine;
use rand::RngCore;
use std::io::{Read, Write};
use std::net::TcpStream;
use std::sync::Arc;
use std::time::{Duration, SystemTime, UNIX_EPOCH};

const CLIENT_VERSION_STRING: &str = "WebGL_2022-0.16.302";
const CLIENT_RESOURCE: &str = "0.16.302";
const CLIENT_PACKAGE: &str = "4.0.13";
const OAUTH_TYPE: u32 = 22;

struct ProxyInfo {
    host: String,
    port: u16,
    auth: Option<String>,
}

fn parse_proxy(raw: &str) -> Option<ProxyInfo> {
    let mut s = raw.trim();
    if let Some(pos) = s.find("://") {
        s = &s[pos + 3..];
    }
    let s = s.trim_end_matches('/');
    let (creds, hostport) = match s.rsplit_once('@') {
        Some((c, h)) => (Some(c), h),
        None => (None, s),
    };
    let (host, port) = match hostport.rsplit_once(':') {
        Some((h, p)) => (h.to_string(), p.parse::<u16>().unwrap_or(8080)),
        None => (hostport.to_string(), 8080),
    };
    if host.is_empty() {
        return None;
    }
    let auth = creds.map(|c| {
        format!(
            "Basic {}",
            base64::engine::general_purpose::STANDARD.encode(c.as_bytes())
        )
    });
    Some(ProxyInfo { host, port, auth })
}

fn home_proxy_file() -> Option<String> {
    let mut bases = Vec::new();
    if let Ok(v) = std::env::var("MR_HOME") {
        if !v.trim().is_empty() {
            bases.push(std::path::PathBuf::from(v));
        }
    }
    if let Ok(v) = std::env::var("USERPROFILE") {
        if !v.trim().is_empty() {
            bases.push(std::path::PathBuf::from(v).join("mahjong-reviewer"));
        }
    }
    if let Ok(v) = std::env::var("HOME") {
        if !v.trim().is_empty() {
            bases.push(std::path::PathBuf::from(v).join("mahjong-reviewer"));
        }
    }
    for base in bases {
        let p = base.join("proxy.txt");
        if let Ok(s) = std::fs::read_to_string(&p) {
            let t = s.trim().trim_start_matches('\u{feff}').trim();
            if !t.is_empty() {
                return Some(t.to_string());
            }
        }
    }
    None
}

fn env_proxy() -> Option<ProxyInfo> {
    for key in [
        "MR_PROXY",
        "HTTPS_PROXY",
        "https_proxy",
        "HTTP_PROXY",
        "http_proxy",
        "ALL_PROXY",
        "all_proxy",
    ] {
        if let Ok(v) = std::env::var(key) {
            if !v.trim().is_empty() {
                if let Some(p) = parse_proxy(&v) {
                    return Some(p);
                }
            }
        }
    }
    if let Some(v) = home_proxy_file() {
        if let Some(p) = parse_proxy(&v) {
            return Some(p);
        }
    }
    None
}

fn connect_tcp(host: &str, port: u16) -> Result<TcpStream, String> {
    if let Some(proxy) = env_proxy() {
        let mut stream = TcpStream::connect((proxy.host.as_str(), proxy.port))
            .map_err(|e| format!("proxy {}:{}: {e}", proxy.host, proxy.port))?;
        stream
            .set_read_timeout(Some(Duration::from_secs(30)))
            .ok();
        stream
            .set_write_timeout(Some(Duration::from_secs(30)))
            .ok();
        let mut req = format!(
            "CONNECT {host}:{port} HTTP/1.1\r\nHost: {host}:{port}\r\nProxy-Connection: Keep-Alive\r\n"
        );
        if let Some(auth) = &proxy.auth {
            req.push_str(&format!("Proxy-Authorization: {auth}\r\n"));
        }
        req.push_str("\r\n");
        stream
            .write_all(req.as_bytes())
            .map_err(|e| format!("proxy write: {e}"))?;
        let mut head = Vec::new();
        let mut b = [0u8; 1];
        loop {
            match stream.read(&mut b) {
                Ok(0) => return Err("proxy closed connection".into()),
                Ok(_) => {
                    head.push(b[0]);
                    if head.ends_with(b"\r\n\r\n") {
                        break;
                    }
                    if head.len() > 8192 {
                        return Err("proxy response too long".into());
                    }
                }
                Err(e) => return Err(format!("proxy read: {e}")),
            }
        }
        let text = String::from_utf8_lossy(&head);
        let status = text.lines().next().unwrap_or("");
        if !status.contains(" 200") {
            return Err(format!("proxy CONNECT failed: {status}"));
        }
        Ok(stream)
    } else {
        let stream = TcpStream::connect((host, port))
            .map_err(|e| format!("connect {host}:{port}: {e}"))?;
        stream
            .set_read_timeout(Some(Duration::from_secs(30)))
            .ok();
        stream
            .set_write_timeout(Some(Duration::from_secs(30)))
            .ok();
        Ok(stream)
    }
}

type TlsStream = rustls::StreamOwned<rustls::ClientConnection, TcpStream>;

fn connect_tls(host: &str, port: u16) -> Result<TlsStream, String> {
    static INIT: std::sync::Once = std::sync::Once::new();
    INIT.call_once(|| {
        let _ = rustls::crypto::ring::default_provider().install_default();
    });
    let tcp = connect_tcp(host, port)?;
    let mut roots = rustls::RootCertStore::empty();
    roots.extend(webpki_roots::TLS_SERVER_ROOTS.iter().cloned());
    let config = rustls::ClientConfig::builder()
        .with_root_certificates(roots)
        .with_no_client_auth();
    let server_name = rustls::pki_types::ServerName::try_from(host.to_string())
        .map_err(|e| format!("server name: {e}"))?;
    let conn = rustls::ClientConnection::new(Arc::new(config), server_name)
        .map_err(|e| format!("tls: {e}"))?;
    Ok(rustls::StreamOwned::new(conn, tcp))
}

fn decode_chunked(body: &[u8]) -> Vec<u8> {
    let mut out = Vec::new();
    let mut pos = 0usize;
    loop {
        let Some(line_end) = body[pos..].windows(2).position(|w| w == b"\r\n") else {
            break;
        };
        let line = String::from_utf8_lossy(&body[pos..pos + line_end]);
        let size_str = line.split(';').next().unwrap_or("").trim();
        let Ok(size) = usize::from_str_radix(size_str, 16) else {
            break;
        };
        pos += line_end + 2;
        if size == 0 {
            break;
        }
        if pos + size > body.len() {
            break;
        }
        out.extend_from_slice(&body[pos..pos + size]);
        pos += size;
        if body.get(pos..pos + 2) == Some(b"\r\n") {
            pos += 2;
        }
    }
    out
}

fn https_request(
    method: &str,
    host: &str,
    path: &str,
    headers: &[(&str, String)],
    body: Option<&str>,
) -> Result<(u16, String), String> {
    let mut stream = connect_tls(host, 443)?;
    let mut req = format!(
        "{method} {path} HTTP/1.1\r\nHost: {host}\r\nConnection: close\r\nAccept-Encoding: identity\r\n"
    );
    if let Some(b) = body {
        req.push_str(&format!("Content-Length: {}\r\n", b.as_bytes().len()));
    }
    for (k, v) in headers {
        req.push_str(&format!("{k}: {v}\r\n"));
    }
    req.push_str("\r\n");
    if let Some(b) = body {
        req.push_str(b);
    }
    stream
        .write_all(req.as_bytes())
        .and_then(|_| stream.flush())
        .map_err(|e| format!("http write: {e}"))?;
    let mut raw = Vec::new();
    stream
        .read_to_end(&mut raw)
        .map_err(|e| format!("http read: {e}"))?;
    let Some(head_end) = raw.windows(4).position(|w| w == b"\r\n\r\n") else {
        return Err("http: no response headers".into());
    };
    let head = String::from_utf8_lossy(&raw[..head_end]);
    let status_line = head.lines().next().unwrap_or("");
    let status: u16 = status_line
        .split_whitespace()
        .nth(1)
        .and_then(|s| s.parse().ok())
        .unwrap_or(0);
    let lower = head.to_lowercase();
    let mut body_bytes = raw[head_end + 4..].to_vec();
    if lower.contains("transfer-encoding: chunked") {
        body_bytes = decode_chunked(&body_bytes);
    }
    Ok((status, String::from_utf8_lossy(&body_bytes).to_string()))
}

fn https_post_json(host: &str, path: &str, headers: &[(&str, String)], body: &str) -> Result<String, String> {
    let (status, text) = https_request("POST", host, path, headers, Some(body))?;
    if status != 200 {
        return Err(format!("http {path}: status {status}"));
    }
    Ok(text)
}

pub fn https_get(host: &str, path: &str, headers: &[(&str, String)]) -> Result<(u16, String), String> {
    https_request("GET", host, path, headers, None)
}

/// Exchanges the Yostar account token for a short-lived Majsoul login code.
fn yostar_quick_login(account_token: &str, uid: &str, device_id: &str) -> Result<String, String> {
    crate::log_stage("login", "Yostar quick-login…");
    let now = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_secs())
        .unwrap_or(0);
    let head = format!(
        "{{\"Region\":\"US\",\"PID\":\"US-MAJONGSOUL\",\"Channel\":\"web\",\"Platform\":\"pc\",\"Version\":\"4.17.5\",\"Lang\":\"en\",\"DeviceID\":\"{device_id}\",\"UID\":\"{uid}\",\"Token\":\"{account_token}\",\"Time\":{now}}}"
    );
    let body = "{}";
    let sign_input = format!("{head}{body}347467131a466f6865d7f2662e38841fbe2adb23");
    let sign = md5::md5_upper(sign_input.as_bytes());
    let authorization = format!("{{\"Head\":{head},\"Sign\":\"{sign}\"}}");
    let headers = vec![
        ("Content-Type", "application/json".to_string()),
        ("Accept", "application/json, text/plain, */*".to_string()),
        ("Origin", "https://mahjongsoul.game.yo-star.com".to_string()),
        ("Referer", "https://mahjongsoul.game.yo-star.com/".to_string()),
        ("User-Agent", "Mozilla/5.0".to_string()),
        ("Authorization", authorization),
    ];
    let text = https_post_json("en-sdk-api.yostarplat.com", "/user/quick-login", &headers, body)?;
    let v: serde_json::Value =
        serde_json::from_str(&text).map_err(|e| format!("quick-login json: {e}"))?;
    if std::env::var("MR_DEBUG").is_ok() {
        eprintln!(
            "quick-login: Code={} Token_len={} Msg={}",
            v["Code"],
            v["Data"]["UserInfo"]["Token"].as_str().map(|s| s.len()).unwrap_or(0),
            v["Msg"]
        );
    }
    let code = v["Data"]["UserInfo"]["Token"].as_str().unwrap_or("");
    if code.is_empty() {
        let msg = v["Msg"].as_str().unwrap_or("");
        return Err(format!("quick-login failed: {msg}"));
    }
    crate::log_stage("login", "Yostar quick-login OK");
    Ok(code.to_string())
}

pub struct Gateway {
    stream: TlsStream,
    host: String,
    next_id: u16,
}

impl Gateway {
    pub fn connect(host: &str) -> Result<Self, String> {
        crate::log_stage("gateway", &format!("Подключение к {host}…"));
        let mut stream = connect_tls(host, 443)?;
        let mut key_bytes = [0u8; 16];
        rand::thread_rng().fill_bytes(&mut key_bytes);
        let key = base64::engine::general_purpose::STANDARD.encode(key_bytes);
        let req = format!(
            "GET /gateway HTTP/1.1\r\nHost: {host}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\nOrigin: https://mahjongsoul.game.yo-star.com\r\nUser-Agent: Mozilla/5.0\r\n\r\n"
        );
        stream
            .write_all(req.as_bytes())
            .map_err(|e| format!("ws handshake write: {e}"))?;
        let mut head = Vec::new();
        let mut b = [0u8; 1];
        loop {
            match stream.read(&mut b) {
                Ok(0) => return Err("ws handshake closed".into()),
                Ok(_) => {
                    head.push(b[0]);
                    if head.ends_with(b"\r\n\r\n") {
                        break;
                    }
                    if head.len() > 16384 {
                        return Err("ws handshake too long".into());
                    }
                }
                Err(e) => return Err(format!("ws handshake read: {e}")),
            }
        }
        let text = String::from_utf8_lossy(&head);
        let status = text.lines().next().unwrap_or("");
        if !status.contains(" 101") {
            return Err(format!("ws handshake failed: {status}"));
        }
        crate::log_stage("gateway", &format!("WebSocket подключён: {host}"));
        Ok(Self {
            stream,
            host: host.to_string(),
            next_id: 1,
        })
    }

    fn send_frame(&mut self, opcode: u8, payload: &[u8]) -> Result<(), String> {
        let mut header = Vec::new();
        header.push(0x80 | opcode);
        let len = payload.len();
        if len < 126 {
            header.push(0x80 | len as u8);
        } else if len <= 0xffff {
            header.push(0x80 | 126);
            header.extend_from_slice(&(len as u16).to_be_bytes());
        } else {
            header.push(0x80 | 127);
            header.extend_from_slice(&(len as u64).to_be_bytes());
        }
        let mut mask = [0u8; 4];
        rand::thread_rng().fill_bytes(&mut mask);
        header.extend_from_slice(&mask);
        let mut data = Vec::with_capacity(payload.len());
        for (i, b) in payload.iter().enumerate() {
            data.push(b ^ mask[i % 4]);
        }
        self.stream
            .write_all(&header)
            .and_then(|_| self.stream.write_all(&data))
            .and_then(|_| self.stream.flush())
            .map_err(|e| format!("ws write: {e}"))
    }

    fn read_exact(&mut self, buf: &mut [u8]) -> Result<(), String> {
        self.stream
            .read_exact(buf)
            .map_err(|e| format!("ws read: {e}"))
    }

    fn recv_frame(&mut self) -> Result<(bool, u8, Vec<u8>), String> {
        loop {
            let mut h = [0u8; 2];
            self.read_exact(&mut h)?;
            let fin = h[0] & 0x80 != 0;
            let opcode = h[0] & 0x0f;
            let masked = h[1] & 0x80 != 0;
            let mut len = (h[1] & 0x7f) as u64;
            if len == 126 {
                let mut b = [0u8; 2];
                self.read_exact(&mut b)?;
                len = u16::from_be_bytes(b) as u64;
            } else if len == 127 {
                let mut b = [0u8; 8];
                self.read_exact(&mut b)?;
                len = u64::from_be_bytes(b);
            }
            let mut mask = [0u8; 4];
            if masked {
                self.read_exact(&mut mask)?;
            }
            if len > 64 * 1024 * 1024 {
                return Err("ws frame too large".into());
            }
            let mut data = vec![0u8; len as usize];
            self.read_exact(&mut data)?;
            if masked {
                for (i, b) in data.iter_mut().enumerate() {
                    *b ^= mask[i % 4];
                }
            }
            match opcode {
                0x9 => {
                    // ping -> pong
                    let _ = self.send_frame(0xa, &data);
                    continue;
                }
                0xa => continue,
                0x8 => return Err("gateway closed connection".into()),
                _ => return Ok((fin, opcode, data)),
            }
        }
    }

    fn recv_message(&mut self) -> Result<Vec<u8>, String> {
        let mut out = Vec::new();
        loop {
            let (fin, opcode, data) = self.recv_frame()?;
            if opcode == 0x1 || opcode == 0x2 || opcode == 0x0 {
                out.extend_from_slice(&data);
                if fin {
                    return Ok(out);
                }
            }
        }
    }

    pub fn call(&mut self, method: &str, payload: &[u8]) -> Result<(String, Vec<u8>), String> {
        let id = self.next_id;
        self.next_id = self.next_id.wrapping_add(1).max(1);
        let w = pb::wrapper(method, payload);
        let mut frame = Vec::with_capacity(3 + w.len());
        frame.push(2);
        frame.push((id & 0xff) as u8);
        frame.push((id >> 8) as u8);
        frame.extend_from_slice(&w);
        self.send_frame(2, &frame)?;
        let debug = std::env::var("MR_DEBUG").is_ok();
        if debug {
            eprintln!("-> {method} (id {id})");
        }
        loop {
            let msg = self.recv_message()?;
            if msg.is_empty() {
                continue;
            }
            let ftype = msg[0];
            if ftype == 3 && msg.len() >= 3 {
                let rid = msg[1] as u16 | ((msg[2] as u16) << 8);
                let (name, data) = pb::parse_wrapper(&msg[3..])?;
                if debug {
                    eprintln!("<- {name} (id {rid}, {} bytes)", data.len());
                }
                if rid == id {
                    return Ok((name, data));
                }
            } else if ftype == 1 && msg.len() > 1 {
                if debug {
                    if let Ok((name, data)) = pb::parse_wrapper(&msg[1..]) {
                        eprintln!("push {name} ({} bytes)", data.len());
                    }
                }
                // Push message; ignore for now (e.g. notifications).
                continue;
            }
        }
    }

    fn request_connection(&mut self, route_type: u32, route_id: &str) -> Result<(), String> {
        crate::log_stage("gateway", &format!("requestConnection ({route_id})…"));
        let mut w = pb::Writer::new();
        w.u32(2, route_type);
        w.str(3, route_id);
        let ts = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .map(|d| d.as_secs())
            .unwrap_or(0);
        w.u64(4, ts);
        w.str(6, "Web");
        let (_name, data) = self.call(".lq.Route.requestConnection", &w.out)?;
        let fields = pb::parse(&data)?;
        let code = pb::error_code(&fields, 1);
        if code != 0 {
            return Err(format!("requestConnection error {code}"));
        }
        Ok(())
    }

    fn heartbeat(&mut self) {
        let mut w = pb::Writer::new();
        w.u32(1, 5000);
        w.u32(2, 0);
        w.u32(3, 11);
        w.u32(4, 5000);
        let _ = self.call(".lq.Route.heartbeat", &w.out);
    }

    /// Authenticates using the Yostar account token and returns the gateway access token.
    pub fn login(&mut self, yostar_token: &str, yostar_uid: &str, device_id: &str) -> Result<(), String> {
        let code = yostar_quick_login(yostar_token, yostar_uid, device_id)?;
        self.request_connection(1, &self.route_guess())?;
        self.heartbeat();
        crate::log_stage("login", "oauth2Auth…");

        // oauth2Auth: exchange the short-lived login code for a Majsoul access token.
        let mut w = pb::Writer::new();
        w.u32(1, OAUTH_TYPE);
        w.str(2, &code);
        w.str(3, yostar_uid);
        w.str(4, CLIENT_VERSION_STRING);
        let (_, data) = self.call(".lq.Lobby.oauth2Auth", &w.out)?;
        let fields = pb::parse(&data)?;
        let code = pb::error_code(&fields, 1);
        if code != 0 {
            return Err(format!("oauth2Auth error {code}"));
        }
        let access_token = pb::get_str(&fields, 2);
        if access_token.is_empty() {
            return Err("oauth2Auth returned empty token".into());
        }

        // oauth2Check
        crate::log_stage("login", "oauth2Check…");
        let mut w = pb::Writer::new();
        w.u32(1, OAUTH_TYPE);
        w.str(2, &access_token);
        let (_, data) = self.call(".lq.Lobby.oauth2Check", &w.out)?;
        let fields = pb::parse(&data)?;
        let code = pb::error_code(&fields, 1);
        if code != 0 {
            return Err(format!("oauth2Check error {code}"));
        }
        if !pb::get_bool(&fields, 2) {
            return Err("oauth2Check: has_account=false".into());
        }

        // oauth2Login
        crate::log_stage("login", "oauth2Login…");
        let mut dev = pb::Writer::new();
        dev.str(1, "pc");
        dev.str(2, "unknown");
        dev.str(3, "windows");
        dev.str(4, "Windows 10");
        dev.bool(5, true);
        dev.str(7, "web");
        dev.u32(10, 150);
        dev.u32(11, 959);
        dev.str(12, "Mozilla/5.0");
        dev.u32(13, 1);
        let mut ver = pb::Writer::new();
        ver.str(1, CLIENT_RESOURCE);
        ver.str(2, CLIENT_PACKAGE);
        let mut rng = [0u8; 16];
        rand::thread_rng().fill_bytes(&mut rng);
        rng[6] = (rng[6] & 0x0f) | 0x40;
        rng[8] = (rng[8] & 0x3f) | 0x80;
        let random_key = format!(
            "{:02x}{:02x}{:02x}{:02x}-{:02x}{:02x}-{:02x}{:02x}-{:02x}{:02x}-{:02x}{:02x}{:02x}{:02x}{:02x}{:02x}",
            rng[0], rng[1], rng[2], rng[3], rng[4], rng[5], rng[6], rng[7], rng[8], rng[9], rng[10], rng[11], rng[12], rng[13], rng[14], rng[15]
        );
        let mut w = pb::Writer::new();
        w.u32(1, OAUTH_TYPE);
        w.str(2, &access_token);
        w.msg(4, &dev);
        w.str(5, &random_key);
        w.msg(6, &ver);
        for p in [1u32, 4, 5, 9, 12] {
            w.u32(8, p);
        }
        w.str(10, CLIENT_VERSION_STRING);
        w.str(11, "en");
        let (_, data) = self.call(".lq.Lobby.oauth2Login", &w.out)?;
        let fields = pb::parse(&data)?;
        let code = pb::error_code(&fields, 1);
        if code != 0 {
            return Err(format!("oauth2Login error {code}"));
        }

        // Notify the lobby that the login is complete; the server expects these
        // calls before serving requests such as fetchGameRecord.
        crate::log_stage("login", "loginBeat / loginSuccess…");
        let alphabet = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
        let mut contract = String::new();
        for _ in 0..32 {
            let idx = (rand::random::<u8>() as usize) % alphabet.len();
            contract.push(alphabet[idx] as char);
        }
        let mut w = pb::Writer::new();
        w.str(1, &contract);
        let _ = self.call(".lq.Lobby.loginBeat", &w.out);
        let _ = self.call(".lq.Lobby.loginSuccess", &[]);
        crate::log_stage("login", "Вход выполнен");
        Ok(())
    }

    fn route_guess(&self) -> String {
        if self.host.contains("engsbk") {
            "en-2".into()
        } else {
            "en-1".into()
        }
    }

    pub fn fetch_game_record(&mut self, game_uuid: &str) -> Result<(Vec<u8>, Vec<u8>), String> {
        crate::log_stage("download", &format!("Запрос записи {game_uuid}…"));
        let mut w = pb::Writer::new();
        w.str(1, game_uuid);
        w.str(2, CLIENT_VERSION_STRING);
        let (_, data) = self.call(".lq.Lobby.fetchGameRecord", &w.out)?;
        let fields = pb::parse(&data)?;
        let code = pb::error_code(&fields, 1);
        if code != 0 {
            let mut detail = String::new();
            if let Ok(Some(err)) = pb::get_msg(&fields, 1) {
                let msg = pb::get_str(&err, 6);
                let args = pb::get_str(&err, 7);
                if !msg.is_empty() {
                    detail.push_str(&msg);
                }
                if !args.is_empty() {
                    if !detail.is_empty() {
                        detail.push(' ');
                    }
                    detail.push_str(&args);
                }
            }
            return Err(if detail.is_empty() {
                format!("fetchGameRecord error {code}")
            } else {
                format!("fetchGameRecord error {code}: {detail}")
            });
        }
        let head = pb::get_bytes(&fields, 3).unwrap_or(&[]).to_vec();
        let body = pb::get_bytes(&fields, 4).unwrap_or(&[]).to_vec();
        if head.is_empty() || body.is_empty() {
            return Err("fetchGameRecord: empty reply".into());
        }
        crate::log_stage(
            "download",
            &format!("Получена запись ({} КБ)", (head.len() + body.len() + 1023) / 1024),
        );
        Ok((head, body))
    }

    pub fn fetch_own_record_list(&mut self, count: usize) -> Result<Vec<(String, u64, u64, u32)>, String> {
        let mut w = pb::Writer::new();
        w.u32(1, 0);
        w.u32(2, count as u32);
        w.u32(3, 0);
        let (_, data) = self.call(".lq.Lobby.fetchGameRecordList", &w.out)?;
        let fields = pb::parse(&data)?;
        let code = pb::error_code(&fields, 1);
        if code != 0 {
            return Err(format!("fetchGameRecordList error {code}"));
        }
        let mut out = Vec::new();
        for rb in pb::list_bytes(&fields, 3) {
            let rf = pb::parse(rb)?;
            let uuid = pb::get_str(&rf, 1);
            let start = pb::get_u64(&rf, 2);
            let end = pb::get_u64(&rf, 3);
            let mut mode = 0u32;
            if let Some(cfg_b) = pb::get_bytes(&rf, 5) {
                if let Ok(cfg) = pb::parse(cfg_b) {
                    if let Some(mode_b) = pb::get_bytes(&cfg, 2) {
                        if let Ok(m) = pb::parse(mode_b) {
                            mode = pb::get_u64(&m, 1) as u32;
                        }
                    }
                }
            }
            out.push((uuid, start, end, mode));
        }
        Ok(out)
    }
}

pub fn default_gateways() -> Vec<&'static str> {
    vec!["engsbk.mahjongsoul.com", "engs.mahjongsoul.com"]
}
