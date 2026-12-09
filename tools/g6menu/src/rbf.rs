//! RBF0 reader and writer (rage binary XML), a port of `sdk/python/gta6mod/formats/rbf.py` (the reference:
//! build 1.0.2.1, findings/phase5/35_ui_system.md §2). The same rules, in the same order, with the same refusals.
//!
//! Token stream after the 4-byte magic `RBF0`:
//!
//! ```text
//! FB FF u16                  version token (1; absent in the legacy form, which has 4-byte numbers)
//! FF FF                      close the current element
//! FD FF u32 n, n bytes       text content of the current element
//! i  t  [u16 n, name]        named token: descriptor i, type t; the name follows when i is the next new descriptor
//!    t = 0x00 element        u16 0, u16 0, u16 attribute count; the next `count` value tokens are attributes
//!    t = 0x10 integer        8 bytes little endian (legacy: 4)
//!    t = 0x20 true, 0x30 false
//!    t = 0x40 float          8-byte double (legacy: 4-byte float)
//!    t = 0x50 vector         3 x 4-byte float
//!    t = 0x60 string         u16 n, n bytes
//! ```
//!
//! A value token that is not an attribute is a leaf `<name value="..."/>`.

use std::fmt;

pub const MAGIC: &[u8; 4] = b"RBF0";
const T_ELEMENT: u8 = 0x00;
const TOK_VERSION: u8 = 0xFB;
const TOK_BYTES: u8 = 0xFD;
const TOK_CLOSE: u8 = 0xFF;
/// Descriptor indexes from 0xFB up are tokens.
const MAX_DESCRIPTORS: usize = TOK_VERSION as usize;
pub const MAX_DEPTH: usize = 256;

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct RbfError(pub String);

impl fmt::Display for RbfError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(&self.0)
    }
}

impl std::error::Error for RbfError {}

fn err<T>(text: String) -> Result<T, RbfError> {
    Err(RbfError(text))
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ValueKind {
    Int,
    True,
    False,
    Float,
    Vec3,
    String,
}

impl ValueKind {
    fn from_token(t: u8) -> Option<ValueKind> {
        Some(match t {
            0x10 => ValueKind::Int,
            0x20 => ValueKind::True,
            0x30 => ValueKind::False,
            0x40 => ValueKind::Float,
            0x50 => ValueKind::Vec3,
            0x60 => ValueKind::String,
            _ => return None,
        })
    }

    fn token(self) -> u8 {
        match self {
            ValueKind::Int => 0x10,
            ValueKind::True => 0x20,
            ValueKind::False => 0x30,
            ValueKind::Float => 0x40,
            ValueKind::Vec3 => 0x50,
            ValueKind::String => 0x60,
        }
    }

    pub fn label(self) -> &'static str {
        match self {
            ValueKind::Int => "int",
            ValueKind::True | ValueKind::False => "bool",
            ValueKind::Float => "float",
            ValueKind::Vec3 => "vec3",
            ValueKind::String => "string",
        }
    }
}

/// A typed value token: an attribute of its element, or a leaf element `<name value=.../>`.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Value {
    pub name: String,
    pub kind: ValueKind,
    /// 8 (version 1) or 4 (legacy) bytes for int and float, 12 for a vector, the string's bytes, empty for bools.
    pub raw: Vec<u8>,
}

impl Value {
    /// The value as text, formatted like the Python reference (`repr` for floats).
    pub fn display(&self) -> String {
        match self.kind {
            ValueKind::True => "true".into(),
            ValueKind::False => "false".into(),
            ValueKind::Int => match self.raw.len() {
                8 => i64::from_le_bytes(self.raw[..8].try_into().unwrap()).to_string(),
                4 => i32::from_le_bytes(self.raw[..4].try_into().unwrap()).to_string(),
                _ => String::new(),
            },
            ValueKind::Float => match self.raw.len() {
                8 => python_float(f64::from_le_bytes(self.raw[..8].try_into().unwrap())),
                4 => python_float(f32::from_le_bytes(self.raw[..4].try_into().unwrap()) as f64),
                _ => String::new(),
            },
            ValueKind::Vec3 => self
                .raw
                .chunks_exact(4)
                .map(|c| python_float(f32::from_le_bytes(c.try_into().unwrap()) as f64))
                .collect::<Vec<_>>()
                .join(", "),
            ValueKind::String => String::from_utf8_lossy(&self.raw).into_owned(),
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Node {
    Element(Element),
    Value(Value),
    /// `FD FF` content block (element text), bytes as stored (a string keeps its NUL).
    Text(Vec<u8>),
}

#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct Element {
    pub name: String,
    /// The two leading u16 of the element token (0 in every file seen; kept for byte-exact writing).
    pub pad: (u16, u16),
    pub attrs: Vec<Value>,
    pub children: Vec<Node>,
}

impl Element {
    pub fn attr(&self, name: &str) -> Option<&Value> {
        self.attrs.iter().find(|a| a.name == name)
    }

    /// The element's text when its only child is a text block (`<Name>PAUSEMENU</Name>`).
    pub fn only_text(&self) -> Option<String> {
        match self.children.as_slice() {
            [Node::Text(data)] => Some(text_of(data)),
            _ => None,
        }
    }

    /// The text of the child element `name` when that child is a plain text property.
    pub fn child_text(&self, name: &str) -> Option<String> {
        self.children.iter().find_map(|c| match c {
            Node::Element(e) if e.name == name && e.attrs.is_empty() => e.only_text(),
            _ => None,
        })
    }
}

/// Text block bytes as text: trailing NULs dropped, invalid UTF-8 replaced.
pub fn text_of(data: &[u8]) -> String {
    let end = data.iter().rposition(|&b| b != 0).map_or(0, |i| i + 1);
    String::from_utf8_lossy(&data[..end]).into_owned()
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Document {
    pub root: Element,
    /// `None`: the legacy form without a version token.
    pub version: Option<u16>,
}

impl Document {
    /// Width of int and float payloads (the reference's rule: 8 when a non-zero version token is present).
    fn width(&self) -> usize {
        if matches!(self.version, Some(v) if v != 0) { 8 } else { 4 }
    }
}

struct Reader<'a> {
    buf: &'a [u8],
    pos: usize,
}

impl<'a> Reader<'a> {
    fn take(&mut self, k: usize) -> Result<&'a [u8], RbfError> {
        match self.pos.checked_add(k) {
            Some(end) if end <= self.buf.len() => {
                let s = &self.buf[self.pos..end];
                self.pos = end;
                Ok(s)
            }
            _ => err(format!("truncated at 0x{:x}", self.pos)),
        }
    }
    fn u16(&mut self) -> Result<u16, RbfError> {
        Ok(u16::from_le_bytes(self.take(2)?.try_into().unwrap()))
    }
    fn u32(&mut self) -> Result<u32, RbfError> {
        Ok(u32::from_le_bytes(self.take(4)?.try_into().unwrap()))
    }
}

pub fn parse(buf: &[u8]) -> Result<Document, RbfError> {
    if buf.len() < 4 || &buf[..4] != MAGIC {
        return err("not RBF0".into());
    }
    let n = buf.len();
    let mut r = Reader { buf, pos: 4 };
    let mut version = None;
    if n >= 8 && buf[4] == TOK_VERSION && buf[5] == 0xFF {
        version = Some(u16::from_le_bytes([buf[6], buf[7]]));
        r.pos = 8;
    }
    let width = if matches!(version, Some(v) if v != 0) { 8 } else { 4 };
    let mut names: Vec<String> = Vec::new();
    // (element, attributes still pending)
    let mut stack: Vec<(Element, usize)> = Vec::new();

    while r.pos < n {
        let at = r.pos;
        let head = r.take(2)?;
        let (idx, typ) = (head[0], head[1]);
        if idx == TOK_CLOSE {
            if typ != 0xFF {
                return err(format!("bad close token at 0x{at:x}"));
            }
            let Some((el, pending)) = stack.pop() else {
                return err(format!("close without element at 0x{at:x}"));
            };
            if pending != 0 {
                return err(format!("element closed with {pending} attributes pending at 0x{at:x}"));
            }
            match stack.last_mut() {
                Some((parent, _)) => parent.children.push(Node::Element(el)),
                None => {
                    if r.pos != n {
                        return err(format!("{} bytes after the root element", n - r.pos));
                    }
                    return Ok(Document { root: el, version });
                }
            }
            continue;
        }
        if idx == TOK_BYTES {
            if typ != 0xFF {
                return err(format!("bad bytes token at 0x{at:x}"));
            }
            let k = r.u32()? as usize;
            let data = r.take(k)?;
            let Some((el, pending)) = stack.last_mut() else {
                return err(format!("content outside an element at 0x{at:x}"));
            };
            if *pending != 0 {
                return err(format!("content while attributes are pending at 0x{at:x}"));
            }
            el.children.push(Node::Text(data.to_vec()));
            continue;
        }
        let idx = idx as usize;
        if idx >= MAX_DESCRIPTORS {
            return err(format!("reserved token 0x{idx:02x} at 0x{at:x}"));
        }
        if idx == names.len() {
            let k = r.u16()? as usize;
            let raw = r.take(k)?;
            if !raw.is_ascii() {
                return err(format!("name is not ASCII at 0x{at:x}"));
            }
            names.push(String::from_utf8_lossy(raw).into_owned());
        } else if idx > names.len() {
            return err(format!("descriptor {idx} undefined (have {}) at 0x{at:x}", names.len()));
        }
        let name = names[idx].clone();
        if typ == T_ELEMENT {
            let p0 = r.u16()?;
            let p1 = r.u16()?;
            let nattr = r.u16()? as usize;
            if let Some((_, pending)) = stack.last() {
                if *pending != 0 {
                    return err(format!("element inside attribute list at 0x{at:x}"));
                }
            }
            if stack.len() >= MAX_DEPTH {
                return err(format!("nesting deeper than {MAX_DEPTH}"));
            }
            stack.push((Element { name, pad: (p0, p1), attrs: Vec::new(), children: Vec::new() }, nattr));
            continue;
        }
        let Some(kind) = ValueKind::from_token(typ) else {
            return err(format!("unknown value type 0x{typ:02x} at 0x{at:x}"));
        };
        let raw = match kind {
            ValueKind::Int | ValueKind::Float => r.take(width)?.to_vec(),
            ValueKind::Vec3 => r.take(12)?.to_vec(),
            ValueKind::True | ValueKind::False => Vec::new(),
            ValueKind::String => {
                let k = r.u16()? as usize;
                r.take(k)?.to_vec()
            }
        };
        let v = Value { name, kind, raw };
        let Some((el, pending)) = stack.last_mut() else {
            return err(format!("value outside an element at 0x{at:x}"));
        };
        if *pending != 0 {
            el.attrs.push(v);
            *pending -= 1;
        } else {
            el.children.push(Node::Value(v));
        }
    }
    err(format!("unterminated document ({} open elements)", stack.len()))
}

struct Writer {
    out: Vec<u8>,
    names: Vec<String>,
    width: usize,
}

impl Writer {
    fn head(&mut self, name: &str, typ: u8) -> Result<(), RbfError> {
        match self.names.iter().position(|n| n == name) {
            Some(i) => self.out.extend_from_slice(&[i as u8, typ]),
            None => {
                let i = self.names.len();
                if i >= MAX_DESCRIPTORS {
                    return err(format!("more than {MAX_DESCRIPTORS} distinct names"));
                }
                if !name.is_ascii() {
                    return err(format!("name '{name}' is not ASCII"));
                }
                let Ok(len) = u16::try_from(name.len()) else {
                    return err("name too long".into());
                };
                self.names.push(name.to_string());
                self.out.extend_from_slice(&[i as u8, typ]);
                self.out.extend_from_slice(&len.to_le_bytes());
                self.out.extend_from_slice(name.as_bytes());
            }
        }
        Ok(())
    }

    fn value(&mut self, v: &Value) -> Result<(), RbfError> {
        self.head(&v.name, v.kind.token())?;
        match v.kind {
            ValueKind::Int | ValueKind::Float => {
                if v.raw.len() != self.width {
                    return err(format!("{}: {}-byte payload required", v.name, self.width));
                }
                self.out.extend_from_slice(&v.raw);
            }
            ValueKind::Vec3 => {
                if v.raw.len() != 12 {
                    return err(format!("{}: 12-byte payload required", v.name));
                }
                self.out.extend_from_slice(&v.raw);
            }
            ValueKind::String => {
                let Ok(len) = u16::try_from(v.raw.len()) else {
                    return err("string too long".into());
                };
                self.out.extend_from_slice(&len.to_le_bytes());
                self.out.extend_from_slice(&v.raw);
            }
            ValueKind::True | ValueKind::False => {}
        }
        Ok(())
    }

    fn element(&mut self, el: &Element, depth: usize) -> Result<(), RbfError> {
        if depth >= MAX_DEPTH {
            return err(format!("nesting deeper than {MAX_DEPTH}"));
        }
        let Ok(nattr) = u16::try_from(el.attrs.len()) else {
            return err("too many attributes".into());
        };
        self.head(&el.name, T_ELEMENT)?;
        for word in [el.pad.0, el.pad.1, nattr] {
            self.out.extend_from_slice(&word.to_le_bytes());
        }
        for a in &el.attrs {
            self.value(a)?;
        }
        for c in &el.children {
            match c {
                Node::Element(e) => self.element(e, depth + 1)?,
                Node::Value(v) => self.value(v)?,
                Node::Text(data) => {
                    let Ok(len) = u32::try_from(data.len()) else {
                        return err("text too long".into());
                    };
                    self.out.extend_from_slice(&[TOK_BYTES, 0xFF]);
                    self.out.extend_from_slice(&len.to_le_bytes());
                    self.out.extend_from_slice(data);
                }
            }
        }
        self.out.extend_from_slice(&[0xFF, 0xFF]);
        Ok(())
    }
}

/// The document as RBF0 bytes. A parsed, unchanged document gives back the bytes it was read from.
pub fn write(doc: &Document) -> Result<Vec<u8>, RbfError> {
    let mut w = Writer { out: MAGIC.to_vec(), names: Vec::new(), width: doc.width() };
    if let Some(v) = doc.version {
        w.out.extend_from_slice(&[TOK_VERSION, 0xFF]);
        w.out.extend_from_slice(&v.to_le_bytes());
    }
    w.element(&doc.root, 0)?;
    Ok(w.out)
}

/// A double the way Python's `repr` prints it (shortest digits; exponent form below 1e-4 and from 1e16).
pub fn python_float(x: f64) -> String {
    if x.is_nan() {
        return "nan".into();
    }
    if x.is_infinite() {
        return if x > 0.0 { "inf".into() } else { "-inf".into() };
    }
    if x == 0.0 {
        return if x.is_sign_negative() { "-0.0".into() } else { "0.0".into() };
    }
    let sci = format!("{x:e}");
    let (mantissa, exp) = sci.split_once('e').expect("LowerExp output has an exponent");
    let exp: i32 = exp.parse().expect("LowerExp exponent is an integer");
    if (-4..16).contains(&exp) {
        let s = format!("{x}");
        if s.contains('.') { s } else { s + ".0" }
    } else {
        format!("{mantissa}e{}{:02}", if exp < 0 { '-' } else { '+' }, exp.abs())
    }
}

fn esc(s: &str) -> String {
    s.replace('&', "&amp;").replace('<', "&lt;").replace('>', "&gt;").replace('"', "&quot;")
}

fn fmt_value(v: &Value) -> String {
    match v.kind {
        ValueKind::String => esc(&v.display()),
        _ => v.display(),
    }
}

/// Readable XML, one line per entry, the same text as the reference's `to_xml` (lossy: value types are not shown).
pub fn to_xml_lines(doc: &Document) -> Vec<String> {
    fn rec(el: &Element, depth: usize, lines: &mut Vec<String>) {
        let ind = " ".repeat(depth);
        let attrs: String = el.attrs.iter().map(|a| format!(" {}=\"{}\"", a.name, fmt_value(a))).collect();
        if el.children.is_empty() {
            lines.push(format!("{ind}<{}{attrs} />", el.name));
            return;
        }
        if let [Node::Text(data)] = el.children.as_slice() {
            lines.push(format!("{ind}<{}{attrs}>{}</{}>", el.name, esc(&text_of(data)), el.name));
            return;
        }
        lines.push(format!("{ind}<{}{attrs}>", el.name));
        for c in &el.children {
            match c {
                Node::Element(e) => rec(e, depth + 1, lines),
                Node::Value(v) => lines.push(format!("{ind} <{} value=\"{}\" />", v.name, fmt_value(v))),
                Node::Text(data) => lines.push(format!("{ind} {}", esc(&text_of(data)))),
            }
        }
        lines.push(format!("{ind}</{}>", el.name));
    }
    let mut lines = Vec::new();
    rec(&doc.root, 0, &mut lines);
    lines
}

pub fn to_xml(doc: &Document) -> String {
    let mut s = to_xml_lines(doc).join("\n");
    s.push('\n');
    s
}

#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct Stats {
    pub elements: usize,
    pub attributes: usize,
    pub values: usize,
    pub texts: usize,
    pub max_depth: usize,
}

pub fn stats(doc: &Document) -> Stats {
    fn rec(el: &Element, depth: usize, s: &mut Stats) {
        s.elements += 1;
        s.attributes += el.attrs.len();
        s.max_depth = s.max_depth.max(depth);
        for c in &el.children {
            match c {
                Node::Element(e) => rec(e, depth + 1, s),
                Node::Value(_) => s.values += 1,
                Node::Text(_) => s.texts += 1,
            }
        }
    }
    let mut s = Stats::default();
    rec(&doc.root, 1, &mut s);
    s
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Hand-built file: `<Root type="Demo" n=7><Name>Hi</Name><w value=242.0/><on value=true/><Root /></Root>`.
    fn sample() -> Vec<u8> {
        let mut b = b"RBF0".to_vec();
        b.extend_from_slice(&[0xFB, 0xFF, 1, 0]);
        b.extend_from_slice(&[0, 0x00, 4, 0]);
        b.extend_from_slice(b"Root");
        b.extend_from_slice(&[0, 0, 0, 0, 2, 0]);
        b.extend_from_slice(&[1, 0x60, 4, 0]);
        b.extend_from_slice(b"type");
        b.extend_from_slice(&[4, 0]);
        b.extend_from_slice(b"Demo");
        b.extend_from_slice(&[2, 0x10, 1, 0, b'n']);
        b.extend_from_slice(&7i64.to_le_bytes());
        b.extend_from_slice(&[3, 0x00, 4, 0]);
        b.extend_from_slice(b"Name");
        b.extend_from_slice(&[0, 0, 0, 0, 0, 0]);
        b.extend_from_slice(&[0xFD, 0xFF, 3, 0, 0, 0, b'H', b'i', 0]);
        b.extend_from_slice(&[0xFF, 0xFF]);
        b.extend_from_slice(&[4, 0x40, 1, 0, b'w']);
        b.extend_from_slice(&242.0f64.to_le_bytes());
        b.extend_from_slice(&[5, 0x20, 2, 0, b'o', b'n']);
        b.extend_from_slice(&[0, 0x00, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF]);
        b.extend_from_slice(&[0xFF, 0xFF]);
        b
    }

    #[test]
    fn reads_the_sample_and_writes_the_same_bytes() {
        let bytes = sample();
        let doc = parse(&bytes).unwrap();
        assert_eq!(doc.version, Some(1));
        assert_eq!(doc.root.name, "Root");
        assert_eq!(doc.root.attr("type").unwrap().display(), "Demo");
        assert_eq!(doc.root.attr("n").unwrap().display(), "7");
        assert_eq!(doc.root.child_text("Name").as_deref(), Some("Hi"));
        assert_eq!(doc.root.children.len(), 4);
        assert_eq!(write(&doc).unwrap(), bytes);
        assert_eq!(
            to_xml(&doc),
            "<Root type=\"Demo\" n=\"7\">\n <Name>Hi</Name>\n <w value=\"242.0\" />\n <on value=\"true\" />\n <Root />\n</Root>\n"
        );
        assert_eq!(stats(&doc), Stats { elements: 3, attributes: 2, values: 2, texts: 1, max_depth: 2 });
    }

    #[test]
    fn reads_the_legacy_form_with_four_byte_numbers() {
        let mut b = b"RBF0".to_vec();
        b.extend_from_slice(&[0, 0x00, 1, 0, b'r', 0, 0, 0, 0, 0, 0]);
        b.extend_from_slice(&[1, 0x10, 1, 0, b'i']);
        b.extend_from_slice(&(-5i32).to_le_bytes());
        b.extend_from_slice(&[2, 0x40, 1, 0, b'f']);
        b.extend_from_slice(&0.5f32.to_le_bytes());
        b.extend_from_slice(&[0xFF, 0xFF]);
        let doc = parse(&b).unwrap();
        assert_eq!(doc.version, None);
        assert_eq!(to_xml(&doc), "<r>\n <i value=\"-5\" />\n <f value=\"0.5\" />\n</r>\n");
        assert_eq!(write(&doc).unwrap(), b);
    }

    #[test]
    fn refuses_broken_files() {
        let good = sample();
        assert_eq!(parse(b"RBF1....").unwrap_err().0, "not RBF0");
        assert_eq!(parse(b"RB").unwrap_err().0, "not RBF0");
        // Every proper prefix is refused, never accepted and never a panic.
        for cut in 4..good.len() {
            assert!(parse(&good[..cut]).is_err(), "prefix of {cut} bytes was accepted");
        }
        let mut extra = good.clone();
        extra.push(0);
        assert_eq!(parse(&extra).unwrap_err().0, "1 bytes after the root element");
        // A reserved descriptor index.
        let mut reserved = good.clone();
        reserved[8] = 0xFC;
        assert!(parse(&reserved).unwrap_err().0.starts_with("reserved token 0xfc"));
        // A descriptor used before it is defined.
        let mut undefined = good.clone();
        undefined[8] = 3;
        assert!(parse(&undefined).unwrap_err().0.starts_with("descriptor 3 undefined"));
        // An unknown value type.
        let mut unknown = good.clone();
        let at = good.windows(2).position(|w| w == [5, 0x20]).unwrap();
        unknown[at + 1] = 0x70;
        assert!(parse(&unknown).unwrap_err().0.starts_with("unknown value type 0x70"));
    }

    #[test]
    fn refuses_nesting_past_the_bound() {
        let mut b = b"RBF0".to_vec();
        b.extend_from_slice(&[0xFB, 0xFF, 1, 0]);
        b.extend_from_slice(&[0, 0x00, 1, 0, b'e', 0, 0, 0, 0, 0, 0]);
        for _ in 0..MAX_DEPTH {
            b.extend_from_slice(&[0, 0x00, 0, 0, 0, 0, 0, 0]);
        }
        assert_eq!(parse(&b).unwrap_err().0, "nesting deeper than 256");
    }

    #[test]
    fn floats_print_like_python_repr() {
        for (x, want) in [
            (242.0, "242.0"),
            (0.1, "0.1"),
            (-1.5, "-1.5"),
            (0.0001, "0.0001"),
            (0.00001, "1e-05"),
            (1.5e-7, "1.5e-07"),
            (1e15, "1000000000000000.0"),
            (1e16, "1e+16"),
            (1.25e300, "1.25e+300"),
            (0.0, "0.0"),
            (-0.0, "-0.0"),
            (f64::INFINITY, "inf"),
            (f64::NEG_INFINITY, "-inf"),
            (0.1f32 as f64, "0.10000000149011612"),
        ] {
            assert_eq!(python_float(x), want);
        }
        assert_eq!(python_float(f64::NAN), "nan");
    }

    /// Dump check, off unless `G6MENU_SAMPLES` names a folder of extracted `.zmt` files (your own dump; none is in
    /// the repository). Every file must re-serialise to the same bytes; where `<stem>.oracle.xml` (written by the
    /// Python reference's `to_xml`) lies next to it, the XML text must be equal too.
    #[test]
    fn dump_files_round_trip_and_match_the_reference_xml() {
        let Some(dir) = std::env::var_os("G6MENU_SAMPLES") else {
            return;
        };
        let mut files = 0;
        let mut with_oracle = 0;
        for entry in std::fs::read_dir(&dir).expect("G6MENU_SAMPLES is a readable folder") {
            let path = entry.unwrap().path();
            if path.extension().and_then(|e| e.to_str()) != Some("zmt") {
                continue;
            }
            let bytes = std::fs::read(&path).unwrap();
            let doc = parse(&bytes).unwrap_or_else(|e| panic!("{}: {e}", path.display()));
            assert!(write(&doc).unwrap() == bytes, "{}: written bytes differ", path.display());
            files += 1;
            let oracle = path.with_extension("oracle.xml");
            if let Ok(want) = std::fs::read(&oracle) {
                // The reference decodes with errors="replace" and Python wrote the text as UTF-8.
                assert!(to_xml(&doc).as_bytes() == want.as_slice(), "{}: XML differs from the reference", path.display());
                with_oracle += 1;
            }
        }
        assert!(files > 0, "no .zmt file in G6MENU_SAMPLES");
        println!("dump check: {files} files round-trip, {with_oracle} equal to the reference XML");
    }
}
