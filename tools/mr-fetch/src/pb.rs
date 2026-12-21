// Minimal protobuf wire helpers. The Majsoul gateway uses protobuf messages with
// a large schema; we only need a small subset of fields for auth and records.

#[derive(Debug, Clone)]
pub struct Field {
    pub id: u32,
    pub wire: u8,
    pub varint: u64,
    pub bytes: Vec<u8>,
}

fn read_varint(buf: &[u8], pos: &mut usize) -> Result<u64, String> {
    let mut value = 0u64;
    let mut shift = 0;
    loop {
        if *pos >= buf.len() {
            return Err("unexpected EOF in varint".into());
        }
        let b = buf[*pos];
        *pos += 1;
        value |= ((b & 0x7f) as u64) << shift;
        if b & 0x80 == 0 {
            return Ok(value);
        }
        shift += 7;
        if shift > 63 {
            return Err("varint too long".into());
        }
    }
}

pub fn parse(buf: &[u8]) -> Result<Vec<Field>, String> {
    let mut out = Vec::new();
    let mut pos = 0usize;
    while pos < buf.len() {
        let key = read_varint(buf, &mut pos)?;
        let id = (key >> 3) as u32;
        let wire = (key & 7) as u8;
        let mut f = Field {
            id,
            wire,
            varint: 0,
            bytes: Vec::new(),
        };
        match wire {
            0 => f.varint = read_varint(buf, &mut pos)?,
            1 => {
                if pos + 8 > buf.len() {
                    return Err("unexpected EOF in fixed64".into());
                }
                f.bytes = buf[pos..pos + 8].to_vec();
                pos += 8;
            }
            2 => {
                let len = read_varint(buf, &mut pos)? as usize;
                if pos + len > buf.len() {
                    return Err("unexpected EOF in bytes".into());
                }
                f.bytes = buf[pos..pos + len].to_vec();
                pos += len;
            }
            5 => {
                if pos + 4 > buf.len() {
                    return Err("unexpected EOF in fixed32".into());
                }
                f.bytes = buf[pos..pos + 4].to_vec();
                pos += 4;
            }
            _ => return Err(format!("unsupported wire type {wire}")),
        }
        out.push(f);
    }
    Ok(out)
}

pub fn get_u64(fields: &[Field], id: u32) -> u64 {
    fields
        .iter()
        .find(|f| f.id == id && f.wire == 0)
        .map(|f| f.varint)
        .unwrap_or(0)
}

pub fn get_i32(fields: &[Field], id: u32) -> i32 {
    get_u64(fields, id) as i32
}

pub fn get_bool(fields: &[Field], id: u32) -> bool {
    get_u64(fields, id) != 0
}

pub fn get_bytes<'a>(fields: &'a [Field], id: u32) -> Option<&'a [u8]> {
    fields
        .iter()
        .find(|f| f.id == id && f.wire == 2)
        .map(|f| f.bytes.as_slice())
}

pub fn get_str(fields: &[Field], id: u32) -> String {
    get_bytes(fields, id)
        .map(|b| String::from_utf8_lossy(b).to_string())
        .unwrap_or_default()
}

pub fn list_bytes<'a>(fields: &'a [Field], id: u32) -> Vec<&'a [u8]> {
    fields
        .iter()
        .filter(|f| f.id == id && f.wire == 2)
        .map(|f| f.bytes.as_slice())
        .collect()
}

pub fn list_str(fields: &[Field], id: u32) -> Vec<String> {
    list_bytes(fields, id)
        .into_iter()
        .map(|b| String::from_utf8_lossy(b).to_string())
        .collect()
}

pub fn list_i32(fields: &[Field], id: u32) -> Vec<i32> {
    let mut out = Vec::new();
    for f in fields.iter().filter(|f| f.id == id) {
        if f.wire == 0 {
            out.push(f.varint as i32);
        } else if f.wire == 2 {
            let mut pos = 0usize;
            while pos < f.bytes.len() {
                if let Ok(v) = read_varint(&f.bytes, &mut pos) {
                    out.push(v as i32);
                } else {
                    break;
                }
            }
        }
    }
    out
}

pub fn get_msg<'a>(fields: &'a [Field], id: u32) -> Result<Option<Vec<Field>>, String> {
    match get_bytes(fields, id) {
        Some(b) => Ok(Some(parse(b)?)),
        None => Ok(None),
    }
}

pub struct Writer {
    pub out: Vec<u8>,
}

impl Writer {
    pub fn new() -> Self {
        Self { out: Vec::new() }
    }
    fn varint(&mut self, mut v: u64) {
        loop {
            let mut b = (v & 0x7f) as u8;
            v >>= 7;
            if v != 0 {
                b |= 0x80;
            }
            self.out.push(b);
            if v == 0 {
                break;
            }
        }
    }
    fn key(&mut self, id: u32, wire: u8) {
        self.varint(((id as u64) << 3) | wire as u64);
    }
    pub fn u64(&mut self, id: u32, v: u64) {
        self.key(id, 0);
        self.varint(v);
    }
    pub fn u32(&mut self, id: u32, v: u32) {
        self.u64(id, v as u64);
    }
    pub fn bool(&mut self, id: u32, v: bool) {
        self.u64(id, if v { 1 } else { 0 });
    }
    pub fn bytes(&mut self, id: u32, v: &[u8]) {
        self.key(id, 2);
        self.varint(v.len() as u64);
        self.out.extend_from_slice(v);
    }
    pub fn str(&mut self, id: u32, v: &str) {
        self.bytes(id, v.as_bytes());
    }
    pub fn msg(&mut self, id: u32, w: &Writer) {
        self.bytes(id, &w.out);
    }
}

/// Encodes the `.lq.Wrapper` message with a method name and payload bytes.
pub fn wrapper(name: &str, data: &[u8]) -> Vec<u8> {
    let mut w = Writer::new();
    w.str(1, name);
    w.bytes(2, data);
    w.out
}

pub fn parse_wrapper(buf: &[u8]) -> Result<(String, Vec<u8>), String> {
    let fields = parse(buf)?;
    Ok((get_str(&fields, 1), get_bytes(&fields, 2).unwrap_or(&[]).to_vec()))
}

pub fn error_code(fields: &[Field], id: u32) -> u32 {
    if let Ok(Some(err)) = get_msg(fields, id) {
        get_u64(&err, 1) as u32
    } else {
        0
    }
}
