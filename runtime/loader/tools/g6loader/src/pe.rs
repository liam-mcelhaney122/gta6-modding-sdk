//! Minimal PE reader: machine, DLL flag and export names, from the file bytes. Every offset is bounds-checked.

pub const MACHINE_AMD64: u16 = 0x8664;
const MAX_EXPORT_NAMES: u32 = 65_536;
const MAX_NAME_LEN: usize = 512;

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PeInfo {
    pub machine: u16,
    pub is_dll: bool,
    pub exports: Vec<String>,
}

impl PeInfo {
    pub fn exports_name(&self, name: &str) -> bool {
        self.exports.iter().any(|e| e == name)
    }
}

fn u16_at(b: &[u8], off: usize) -> Option<u16> {
    Some(u16::from_le_bytes(b.get(off..off.checked_add(2)?)?.try_into().ok()?))
}
fn u32_at(b: &[u8], off: usize) -> Option<u32> {
    Some(u32::from_le_bytes(b.get(off..off.checked_add(4)?)?.try_into().ok()?))
}

struct Section {
    va: u32,
    vsize: u32,
    raw: u32,
    raw_size: u32,
}

fn rva_to_off(sections: &[Section], rva: u32) -> Option<usize> {
    sections.iter().find_map(|s| {
        let span = s.vsize.max(s.raw_size);
        let delta = rva.checked_sub(s.va)?;
        (delta < span && delta < s.raw_size).then(|| s.raw.checked_add(delta).map(|o| o as usize))?
    })
}

pub fn parse(bytes: &[u8]) -> Result<PeInfo, String> {
    let bad = |what: &str| format!("not a PE file: {what}");
    if bytes.get(0..2) != Some(b"MZ") {
        return Err(bad("no MZ header"));
    }
    let pe = u32_at(bytes, 0x3c).ok_or_else(|| bad("truncated DOS header"))? as usize;
    if bytes.get(pe..pe.saturating_add(4)) != Some(b"PE\0\0") {
        return Err(bad("no PE signature"));
    }
    let fh = pe + 4;
    let machine = u16_at(bytes, fh).ok_or_else(|| bad("truncated file header"))?;
    let nsections = u16_at(bytes, fh + 2).ok_or_else(|| bad("truncated file header"))? as usize;
    let opt_size = u16_at(bytes, fh + 16).ok_or_else(|| bad("truncated file header"))? as usize;
    let characteristics = u16_at(bytes, fh + 18).ok_or_else(|| bad("truncated file header"))?;
    let opt = fh + 20;
    let magic = u16_at(bytes, opt).ok_or_else(|| bad("truncated optional header"))?;
    // Data directories start at +96 (PE32) or +112 (PE32+); the count sits 4 bytes before them.
    let dirs = match magic {
        0x10b => opt + 96,
        0x20b => opt + 112,
        _ => return Err(bad("unknown optional header magic")),
    };
    let ndirs = u32_at(bytes, dirs - 4).ok_or_else(|| bad("truncated optional header"))?;

    let sec0 = opt + opt_size;
    let mut sections = Vec::with_capacity(nsections.min(96));
    for i in 0..nsections.min(96) {
        let s = sec0 + i * 40;
        let field = |o: usize| u32_at(bytes, s + o).ok_or_else(|| bad("truncated section table"));
        sections.push(Section { vsize: field(8)?, va: field(12)?, raw_size: field(16)?, raw: field(20)? });
    }

    let mut exports = Vec::new();
    let export_rva = if ndirs >= 1 { u32_at(bytes, dirs).unwrap_or(0) } else { 0 };
    if export_rva != 0 {
        let dir = rva_to_off(&sections, export_rva).ok_or_else(|| bad("export directory outside the sections"))?;
        let nnames = u32_at(bytes, dir + 24).ok_or_else(|| bad("truncated export directory"))?;
        let names_rva = u32_at(bytes, dir + 32).ok_or_else(|| bad("truncated export directory"))?;
        if nnames > MAX_EXPORT_NAMES {
            return Err(bad("implausible export name count"));
        }
        if nnames > 0 {
            let names = rva_to_off(&sections, names_rva).ok_or_else(|| bad("export name table outside the sections"))?;
            for i in 0..nnames as usize {
                let name_rva = u32_at(bytes, names + i * 4).ok_or_else(|| bad("truncated export name table"))?;
                let off = rva_to_off(&sections, name_rva).ok_or_else(|| bad("export name outside the sections"))?;
                let tail = bytes.get(off..).ok_or_else(|| bad("export name outside the file"))?;
                let len = tail.iter().take(MAX_NAME_LEN).position(|&c| c == 0).ok_or_else(|| bad("unterminated export name"))?;
                exports.push(String::from_utf8_lossy(&tail[..len]).into_owned());
            }
        }
    }
    Ok(PeInfo { machine, is_dll: characteristics & 0x2000 != 0, exports })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rejects_garbage_and_truncation() {
        assert!(parse(b"").is_err());
        assert!(parse(b"MZ").is_err());
        assert!(parse(&[0u8; 4096]).is_err());
        let mut mz = vec![0u8; 0x40];
        mz[0] = b'M';
        mz[1] = b'Z';
        mz[0x3c] = 0xF0; // e_lfanew beyond the buffer
        assert!(parse(&mz).is_err());
    }

    #[test]
    fn reads_a_real_system_dll() {
        let root = std::env::var_os("SystemRoot").expect("SystemRoot");
        let path = std::path::Path::new(&root).join("System32").join("kernel32.dll");
        let info = parse(&std::fs::read(path).expect("read kernel32.dll")).expect("parse kernel32.dll");
        assert_eq!(info.machine, MACHINE_AMD64);
        assert!(info.is_dll);
        assert!(info.exports_name("LoadLibraryW"));
        assert!(!info.exports_name("g6_plugin_query"));
    }

    #[test]
    fn every_truncation_of_a_real_dll_is_an_error_or_a_parse_never_a_panic() {
        let root = std::env::var_os("SystemRoot").expect("SystemRoot");
        let bytes = std::fs::read(std::path::Path::new(&root).join("System32").join("version.dll")).expect("read version.dll");
        for cut in (0..bytes.len().min(8192)).step_by(7) {
            let _ = parse(&bytes[..cut]);
        }
    }
}
