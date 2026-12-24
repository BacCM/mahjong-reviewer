use crate::pb;
use serde_json::{json, Value};
use std::array;

const TSUMOGIRI: i32 = 60;

fn tm2t(s: &str) -> i32 {
    let b = s.as_bytes();
    if b.len() < 2 {
        return 0;
    }
    let num = if b[0].is_ascii_digit() {
        (b[0] - b'0') as i32
    } else {
        0
    };
    let suit = match b[1] {
        b'm' => 1,
        b'p' => 2,
        b's' => 3,
        _ => 4,
    };
    if num == 0 {
        50 + suit
    } else {
        10 * suit + num
    }
}

fn deaka(t: i32) -> i32 {
    if t / 10 == 5 {
        10 * (t % 10) + (t / 10)
    } else {
        t
    }
}

fn makeaka(t: i32) -> i32 {
    if t % 10 == 5 {
        10 * (t % 10) + (t / 10)
    } else {
        t
    }
}

fn relative(seat0: i32, seat1: i32) -> i32 {
    (seat0 - seat1 + 3).rem_euclid(4)
}

fn civil_from_days(z: i64) -> (i64, u32, u32) {
    let z = z + 719468;
    let era = if z >= 0 { z } else { z - 146096 } / 146097;
    let doe = (z - era * 146097) as u64;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    let y = yoe as i64 + era * 400;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = (doy - (153 * mp + 2) / 5 + 1) as u32;
    let m = if mp < 10 { mp + 3 } else { mp - 9 } as u32;
    let y = if m <= 2 { y + 1 } else { y };
    (y, m, d)
}

fn format_utc(unix: u64) -> String {
    let secs = unix as i64;
    let days = secs.div_euclid(86400);
    let rem = secs.rem_euclid(86400);
    let (y, m, d) = civil_from_days(days);
    format!(
        "{:04}-{:02}-{:02} {:02}:{:02}",
        y,
        m,
        d,
        rem / 3600,
        (rem % 3600) / 60
    )
}

#[derive(Default, Clone)]
struct Account {
    seat: u32,
    nickname: String,
    level_score: u32,
}

#[derive(Default, Clone)]
struct PlayerResult {
    seat: u32,
    total_point: i32,
    part_point_1: i32,
}

#[derive(Default)]
struct Head {
    uuid: String,
    end_time: u64,
    mode: u32,
    mode_id: u32,
    room_id: u32,
    contest_uid: u32,
    dora_count: u32,
    accounts: Vec<Account>,
    players: Vec<PlayerResult>,
}

struct Kyoku {
    round: [i32; 3],
    initscores: [i32; 4],
    doras: Vec<i32>,
    haipais: [Vec<i32>; 4],
    draws: [Vec<Value>; 4],
    discards: [Vec<Value>; 4],
    nplayers: usize,
    dealerseat: usize,
    ldseat: i32,
    nriichi: i32,
    nkan: i32,
    poppedtile: Option<i32>,
}

impl Kyoku {
    fn new(fields: &[pb::Field], nplayers: usize) -> Result<Self, String> {
        let chang = pb::get_i32(fields, 1);
        let ju = pb::get_i32(fields, 2) as usize;
        let ben = pb::get_i32(fields, 3);
        let liqibang = pb::get_i32(fields, 6);
        let mut scores = pb::list_i32(fields, 5);
        scores.resize(4, 0);
        let doras: Vec<i32> = {
            let ds = pb::list_str(fields, 16);
            if !ds.is_empty() {
                ds.into_iter().map(|s| tm2t(&s)).collect()
            } else {
                let d = pb::get_str(fields, 4);
                if d.is_empty() {
                    vec![]
                } else {
                    vec![tm2t(&d)]
                }
            }
        };
        let mut haipais: [Vec<i32>; 4] = array::from_fn(|_| Vec::new());
        for seat in 0..4usize {
            let id = 7 + seat as u32;
            let mut tiles: Vec<i32> = pb::list_str(fields, id)
                .into_iter()
                .map(|s| tm2t(&s))
                .collect();
            if tiles.len() > 13 {
                haipais[seat] = tiles.drain(..13).collect();
            } else {
                haipais[seat] = tiles;
            }
            if haipais[seat].len() < 13 {
                haipais[seat].resize(13, 0);
            }
        }
        let mut draws: [Vec<Value>; 4] = array::from_fn(|_| Vec::new());
        // If the dealer received 14 tiles in tiles{ju}, keep the 14th as the
        // first draw.
        if ju < 4 {
            let id = 7 + ju as u32;
            let all: Vec<i32> = pb::list_str(fields, id)
                .into_iter()
                .map(|s| tm2t(&s))
                .collect();
            let popped = if all.len() > 13 {
                Some(all[13])
            } else {
                None
            };
            if let Some(p) = popped {
                draws[ju].push(json!(p));
                haipais[ju] = all[..13].to_vec();
            }
        }
        Ok(Self {
            round: [4 * chang + ju as i32, ben, liqibang],
            initscores: [scores[0], scores[1], scores[2], scores[3]],
            doras,
            haipais,
            draws,
            discards: array::from_fn(|_| Vec::new()),
            nplayers,
            dealerseat: ju,
            ldseat: -1,
            nriichi: 0,
            nkan: 0,
            poppedtile: None,
        })
    }

    fn dump(&self, uras: Vec<i32>) -> Vec<Value> {
        let mut v: Vec<Value> = vec![
            json!(self.round),
            json!(self.initscores),
            json!(self.doras),
            json!(uras),
        ];
        for seat in 0..4 {
            v.push(json!(self.haipais[seat]));
            v.push(Value::Array(self.draws[seat].clone()));
            v.push(Value::Array(self.discards[seat].clone()));
        }
        v
    }
}

pub fn format_timestamp(unix: u64) -> String {
    format_utc(unix)
}

fn parse_head(head_bytes: &[u8]) -> Result<Head, String> {
    let fields = pb::parse(head_bytes)?;
    let mut head = Head {
        uuid: pb::get_str(&fields, 1),
        end_time: pb::get_u64(&fields, 3),
        ..Default::default()
    };
    if let Some(config_bytes) = pb::get_bytes(&fields, 5) {
        let cfg = pb::parse(config_bytes)?;
        if let Some(mode_bytes) = pb::get_bytes(&cfg, 2) {
            let mode = pb::parse(mode_bytes)?;
            head.mode = pb::get_u64(&mode, 1) as u32;
            if let Some(rule_bytes) = pb::get_bytes(&mode, 6) {
                let rule = pb::parse(rule_bytes)?;
                head.dora_count = pb::get_u64(&rule, 3) as u32;
            }
        }
        if let Some(meta_bytes) = pb::get_bytes(&cfg, 3) {
            let meta = pb::parse(meta_bytes)?;
            head.room_id = pb::get_u64(&meta, 1) as u32;
            head.mode_id = pb::get_u64(&meta, 2) as u32;
            head.contest_uid = pb::get_u64(&meta, 3) as u32;
        }
    }
    for acc_bytes in pb::list_bytes(&fields, 11) {
        let a = pb::parse(acc_bytes)?;
        let mut acc = Account {
            seat: pb::get_u64(&a, 2) as u32,
            nickname: pb::get_str(&a, 3),
            ..Default::default()
        };
        if let Some(lvl_bytes) = pb::get_bytes(&a, 7) {
            if let Ok(lvl) = pb::parse(lvl_bytes) {
                acc.level_score = pb::get_u64(&lvl, 2) as u32;
            }
        }
        head.accounts.push(acc);
    }
    head.accounts.sort_by_key(|a| a.seat);
    if let Some(res_bytes) = pb::get_bytes(&fields, 12) {
        let res = pb::parse(res_bytes)?;
        for p_bytes in pb::list_bytes(&res, 1) {
            let p = pb::parse(p_bytes)?;
            head.players.push(PlayerResult {
                seat: pb::get_u64(&p, 1) as u32,
                total_point: pb::get_i32(&p, 2),
                part_point_1: pb::get_i32(&p, 3),
            });
        }
    }
    head.players.sort_by_key(|p| p.seat);
    Ok(head)
}

fn hule_info(fields: &[pb::Field]) -> Result<(i32, bool, i32, bool, i32, i32, i32, i32, i32, Vec<i32>), String> {
    let seat = pb::get_u64(fields, 4) as i32;
    let zimo = pb::get_bool(fields, 5);
    let qinjia = pb::get_bool(fields, 6);
    let liqi = pb::get_bool(fields, 7);
    let li_doras: Vec<i32> = pb::list_str(fields, 9)
        .into_iter()
        .map(|s| tm2t(&s))
        .collect();
    let yiman = pb::get_bool(fields, 10);
    let count = pb::get_u64(fields, 11) as i32;
    let fu = pb::get_u64(fields, 13) as i32;
    let _ = (liqi, yiman, count, fu);
    let point_rong = pb::get_u64(fields, 15) as i32;
    let point_zimo_qin = pb::get_u64(fields, 16) as i32;
    let point_zimo_xian = pb::get_u64(fields, 17) as i32;
    Ok((seat, zimo, 0, qinjia, point_rong, point_zimo_qin, point_zimo_xian, 0, 0, li_doras))
}

fn push_result_entry(mut entry: Vec<Value>, results: Vec<Value>) -> Value {
    entry.push(Value::Array(results));
    Value::Array(entry)
}

pub fn convert(head_bytes: &[u8], body: &[u8]) -> Result<Value, String> {
    let head = parse_head(head_bytes)?;
    let nplayers = if head.accounts.len() == 3 || (21..=26).contains(&head.mode_id) {
        3
    } else {
        4
    };
    if nplayers < 4 {
        return Err("Mahjong Soul sanma logs are not supported".into());
    }
    if head.uuid.is_empty() {
        return Err("record has no uuid".into());
    }
    let body_inner = match pb::parse_wrapper(body) {
        Ok((_, data)) if !data.is_empty() => data,
        _ => body.to_vec(),
    };
    let body_fields = pb::parse(&body_inner)?;
    let actions = pb::list_bytes(&body_fields, 3);
    let mut log: Vec<Value> = Vec::new();
    let mut kyoku: Option<Kyoku> = None;

    for action_bytes in actions {
        let action = pb::parse(action_bytes)?;
        let result_bytes = match pb::get_bytes(&action, 3) {
            Some(b) if !b.is_empty() => b,
            _ => continue,
        };
        let (name, data) = pb::parse_wrapper(result_bytes)?;
        let short = name.rsplit('.').next().unwrap_or(&name);
        let fields = match pb::parse(&data) {
            Ok(f) => f,
            Err(e) => return Err(format!("{short}: {e}")),
        };
        match short {
            "RecordNewRound" => {
                kyoku = Some(Kyoku::new(&fields, nplayers)?);
                if let Some(k) = kyoku.as_mut() {
                    let id = 7 + k.dealerseat as u32;
                    let all: Vec<i32> = pb::list_str(&fields, id)
                        .into_iter()
                        .map(|s| tm2t(&s))
                        .collect();
                    if all.len() > 13 {
                        k.poppedtile = Some(all[13]);
                    }
                }
            }
            "RecordDealTile" => {
                let k = kyoku.as_mut().ok_or("RecordDealTile without round")?;
                let seat = pb::get_u64(&fields, 1) as usize;
                let tile = pb::get_str(&fields, 2);
                if !tile.is_empty() && seat < 4 {
                    k.draws[seat].push(json!(tm2t(&tile)));
                }
                let ds = pb::list_str(&fields, 6);
                if !ds.is_empty() && ds.len() > k.doras.len() {
                    k.doras = ds.into_iter().map(|s| tm2t(&s)).collect();
                }
            }
            "RecordDiscardTile" => {
                let k = kyoku.as_mut().ok_or("RecordDiscardTile without round")?;
                let seat = pb::get_u64(&fields, 1) as i32;
                let tile = pb::get_str(&fields, 2);
                let is_liqi = pb::get_bool(&fields, 3);
                let moqie = pb::get_bool(&fields, 5);
                let mut symbol = if moqie { TSUMOGIRI } else { tm2t(&tile) };
                let su = seat as usize;
                if seat as usize == k.dealerseat
                    && k.discards[su].is_empty()
                    && k.poppedtile == Some(symbol)
                {
                    symbol = TSUMOGIRI;
                }
                let mut val = json!(symbol);
                if is_liqi {
                    k.nriichi += 1;
                    val = json!(format!("r{symbol}"));
                }
                if su < 4 {
                    k.discards[su].push(val);
                }
                k.ldseat = seat;
                let ds = pb::list_str(&fields, 8);
                if !ds.is_empty() && ds.len() > k.doras.len() {
                    k.doras = ds.into_iter().map(|s| tm2t(&s)).collect();
                }
            }
            "RecordChiPengGang" => {
                let k = kyoku.as_mut().ok_or("RecordChiPengGang without round")?;
                let seat = pb::get_u64(&fields, 1) as i32;
                let ctype = pb::get_u64(&fields, 2) as i32;
                let tiles: Vec<i32> = pb::list_str(&fields, 3).into_iter().map(|s| tm2t(&s)).collect();
                if tiles.len() < 3 || seat < 0 || seat >= 4 {
                    continue;
                }
                let su = seat as usize;
                match ctype {
                    0 => {
                        let s = format!("c{}{}{}", tiles[2], tiles[0], tiles[1]);
                        k.draws[su].push(json!(s));
                    }
                    1 => {
                        let mut wt: Vec<String> = tiles.iter().map(|t| t.to_string()).collect();
                        let idx = relative(seat, k.ldseat) as usize;
                        let last = wt.pop().unwrap_or_default();
                        wt.insert(idx.min(wt.len()), format!("p{last}"));
                        k.draws[su].push(json!(wt.concat()));
                    }
                    2 => {
                        let mut wt: Vec<String> = tiles.iter().map(|t| t.to_string()).collect();
                        let idx = relative(seat, k.ldseat) as usize;
                        let last = wt.pop().unwrap_or_default();
                        let pos = if idx == 2 { 3 } else { idx };
                        wt.insert(pos.min(wt.len()), format!("m{last}"));
                        k.draws[su].push(json!(wt.concat()));
                        k.discards[su].push(json!(0));
                        k.nkan += 1;
                    }
                    _ => {}
                }
            }
            "RecordAnGangAddGang" => {
                let k = kyoku.as_mut().ok_or("RecordAnGangAddGang without round")?;
                let seat = pb::get_u64(&fields, 1) as i32;
                let ctype = pb::get_u64(&fields, 2) as i32;
                let tile = pb::get_str(&fields, 3);
                let su = seat as usize;
                if su >= 4 {
                    continue;
                }
                k.ldseat = seat;
                let mut til = tm2t(&tile);
                match ctype {
                    3 => {
                        let mut candidates: Vec<(bool, usize, i32)> = Vec::new();
                        for (i, t) in k.haipais[su].iter().enumerate() {
                            if deaka(*t) == deaka(til) {
                                candidates.push((false, i, *t));
                            }
                        }
                        for (i, v) in k.draws[su].iter().enumerate() {
                            if let Some(n) = v.as_i64() {
                                let n = n as i32;
                                if deaka(n) == deaka(til) {
                                    candidates.push((true, i, n));
                                }
                            }
                        }
                        if let Some((_, _, last)) = candidates.pop() {
                            til = last;
                        }
                        let mut s = String::new();
                        for (is_draw, idx, t) in candidates.iter().take(3) {
                            let keep = *is_draw;
                            let _ = keep;
                            let _ = idx;
                            s.push_str(&t.to_string());
                        }
                        s.push('a');
                        s.push_str(&til.to_string());
                        k.discards[su].push(json!(s));
                        k.nkan += 1;
                    }
                    2 => {
                        let needle1 = format!("p{}", deaka(til));
                        let needle2 = format!("p{}", makeaka(til));
                        let pos = k.draws[su].iter().position(|v| {
                            v.as_str()
                                .map(|s| s.contains(&needle1) || s.contains(&needle2))
                                .unwrap_or(false)
                        });
                        if let Some(pos) = pos {
                            if let Some(s) = k.draws[su][pos].as_str() {
                                let replaced = s.replacen('p', &format!("k{til}"), 1);
                                k.discards[su].push(json!(replaced));
                            }
                        }
                        k.nkan += 1;
                    }
                    _ => {}
                }
            }
            "RecordBaBei" => {
                if let Some(k) = kyoku.as_mut() {
                    let seat = pb::get_u64(&fields, 1) as usize;
                    if seat < 4 {
                        k.discards[seat].push(json!("f44"));
                    }
                }
            }
            "RecordHule" => {
                let k = kyoku.as_mut().ok_or("RecordHule without round")?;
                let hules = pb::list_bytes(&fields, 1);
                let aggregate = pb::list_i32(&fields, 3);
                let mut ura: Vec<i32> = Vec::new();
                let mut infos = Vec::new();
                for hb in hules {
                    let hf = pb::parse(hb)?;
                    let info = hule_info(&hf)?;
                    if info.9.len() > ura.len() {
                        ura = info.9.clone();
                    }
                    infos.push(info);
                }
                let entry = k.dump(ura);
                let mut results: Vec<Value> = vec![json!("和了")];
                for (idx, info) in infos.iter().enumerate() {
                    let (seat, zimo, _, qinjia, point_rong, p_qin, p_xian, _, _, _) = *info;
                    let target = if zimo { seat } else { k.ldseat };
                    let mut delta = [0i32; 4];
                    if infos.len() == 1 && aggregate.len() >= 4 {
                        for i in 0..4 {
                            delta[i] = aggregate[i];
                        }
                    } else {
                        let hb = k.round[1] * 100;
                        let rp = k.nriichi * 1000 - if infos.len() > 1 { 0 } else { 0 };
                        if zimo {
                            for i in 0..k.nplayers {
                                delta[i] = -(hb + p_xian);
                            }
                            if seat as usize == k.dealerseat {
                                delta[seat as usize] =
                                    rp + (k.nplayers as i32 - 1) * (hb + p_xian);
                            } else {
                                delta[seat as usize] =
                                    rp + hb + p_qin + (k.nplayers as i32 - 2) * (hb + p_xian);
                                delta[k.dealerseat] = -hb - p_qin;
                            }
                        } else {
                            delta[seat as usize] = (k.nplayers as i32 - 1) * hb + point_rong;
                            if k.ldseat >= 0 {
                                delta[k.ldseat as usize] = -(k.nplayers as i32 - 1) * hb - point_rong;
                            }
                        }
                        let _ = qinjia;
                    }
                    let _ = idx;
                    results.push(json!(delta));
                    results.push(json!([seat, target, seat]));
                }
                log.push(push_result_entry(entry, results));
            }
            "RecordNoTile" => {
                let k = kyoku.as_mut().ok_or("RecordNoTile without round")?;
                let mut delta = [0i32; 4];
                for sb in pb::list_bytes(&fields, 3) {
                    let sf = pb::parse(sb)?;
                    let d = pb::list_i32(&sf, 3);
                    for (i, v) in d.iter().enumerate() {
                        if i < 4 {
                            delta[i] += *v;
                        }
                    }
                }
                let entry = k.dump(Vec::new());
                log.push(push_result_entry(entry, vec![json!("流局"), json!(delta)]));
            }
            "RecordLiuJu" => {
                let k = kyoku.as_mut().ok_or("RecordLiuJu without round")?;
                let entry = k.dump(Vec::new());
                log.push(push_result_entry(entry, vec![json!("流局")]));
            }
            _ => {}
        }
    }
    if log.is_empty() {
        return Err("record contains no rounds".into());
    }

    let room = match head.mode_id {
        1 | 2 => "銅の間",
        3 | 4 => "銀の間",
        5 | 6 | 8 | 9 => "金の間",
        11 | 12 => "玉の間",
        15 | 16 => "王座の間",
        _ => "",
    };
    let mut ruledisp = String::new();
    if !room.is_empty() {
        ruledisp.push_str(room);
    } else if head.room_id != 0 {
        ruledisp.push_str("友人戦");
    } else if head.contest_uid != 0 {
        ruledisp.push_str("大会戦");
    }
    ruledisp.push_str(if head.mode == 1 { "東" } else { "南" });
    if !room.is_empty() || head.dora_count > 0 {
        ruledisp.push_str("喰赤");
    }

    let mut names = vec![String::new(); 4];
    let mut rates = vec![0u32; 4];
    let mut sx = vec!["C".to_string(); 4];
    for (i, acc) in head.accounts.iter().enumerate() {
        if i < 4 {
            names[i] = acc.nickname.clone();
            rates[i] = acc.level_score;
        }
    }
    let mut sc = vec![json!(0); 8];
    for p in &head.players {
        let s = p.seat as usize;
        if s < 4 {
            sc[2 * s] = json!(p.part_point_1);
            sc[2 * s + 1] = json!((p.total_point as f64) / 1000.0);
        }
    }
    let _ = &mut sx;
    let date = format_utc(head.end_time);
    Ok(json!({
        "ver": "2.3",
        "ref": head.uuid,
        "ratingc": "PF4",
        "rule": {"disp": ruledisp, "aka51": 1, "aka52": 1, "aka53": 1},
        "lobby": 0,
        "dan": ["", "", "", ""],
        "rate": rates,
        "sx": sx,
        "name": names,
        "sc": sc,
        "played_ts": head.end_time,
        "title": [ruledisp, date],
        "log": log,
    }))
}
