//! Reading and writing files without changing bytes the user didn't edit.
//!
//! * Text that isn't valid UTF-8 is read as Windows-1252 (the usual encoding
//!   of older Windows files) and written back in the same encoding, so a save
//!   never turns bytes into `�`. Windows-1252's five unused bytes (0x81, 0x8D,
//!   0x8F, 0x90, 0x9D) map to U+0081 etc., so every byte round-trips exactly.
//! * A UTF-8 byte-order mark is remembered and written back.
//! * Saves go to a temporary file beside the target, which is then renamed
//!   over it, so a crash or a full disk can't leave a half-written file.

use std::fs::{self, File};
use std::io::{self, Write};
use std::path::Path;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Encoding {
    Utf8,
    Utf8Bom,
    Windows1252,
}

impl Encoding {
    /// Short name for the status bar; None for plain UTF-8.
    pub fn label(self) -> Option<&'static str> {
        match self {
            Encoding::Utf8 => None,
            Encoding::Utf8Bom => Some("UTF-8 BOM"),
            Encoding::Windows1252 => Some("Windows-1252"),
        }
    }
}

/// Characters for bytes 0x80..=0x9F in Windows-1252. The five bytes the
/// code page leaves undefined map to the matching C1 control character.
const CP1252_HIGH: [char; 32] = [
    '\u{20AC}', '\u{0081}', '\u{201A}', '\u{0192}', '\u{201E}', '\u{2026}', '\u{2020}', '\u{2021}',
    '\u{02C6}', '\u{2030}', '\u{0160}', '\u{2039}', '\u{0152}', '\u{008D}', '\u{017D}', '\u{008F}',
    '\u{0090}', '\u{2018}', '\u{2019}', '\u{201C}', '\u{201D}', '\u{2022}', '\u{2013}', '\u{2014}',
    '\u{02DC}', '\u{2122}', '\u{0161}', '\u{203A}', '\u{0153}', '\u{009D}', '\u{017E}', '\u{0178}',
];

/// Decode file bytes, choosing the encoding.
pub fn decode(bytes: &[u8]) -> (String, Encoding) {
    if let Some(rest) = bytes.strip_prefix(b"\xEF\xBB\xBF") {
        if let Ok(s) = std::str::from_utf8(rest) {
            return (s.to_string(), Encoding::Utf8Bom);
        }
    }
    if let Ok(s) = std::str::from_utf8(bytes) {
        return (s.to_string(), Encoding::Utf8);
    }
    let s = bytes
        .iter()
        .map(|&b| match b {
            0x80..=0x9F => CP1252_HIGH[(b - 0x80) as usize],
            _ => b as char, // 0x00-0x7F and 0xA0-0xFF are the same code points
        })
        .collect();
    (s, Encoding::Windows1252)
}

/// Encode text for saving. For Windows-1252, returns the first character the
/// code page can't hold as the error.
pub fn encode(text: &str, enc: Encoding) -> Result<Vec<u8>, char> {
    match enc {
        Encoding::Utf8 => Ok(text.as_bytes().to_vec()),
        Encoding::Utf8Bom => {
            let mut v = b"\xEF\xBB\xBF".to_vec();
            v.extend_from_slice(text.as_bytes());
            Ok(v)
        }
        Encoding::Windows1252 => text
            .chars()
            .map(|ch| {
                let cp = ch as u32;
                if cp < 0x80 || (0xA0..=0xFF).contains(&cp) {
                    Ok(cp as u8)
                } else {
                    CP1252_HIGH.iter().position(|&c| c == ch).map(|i| 0x80 + i as u8).ok_or(ch)
                }
            })
            .collect(),
    }
}

/// Write `data` to `path` so that the file is either the old or the new
/// version, never a partial one: write a temporary file in the same folder,
/// flush it to disk, then rename it over the target.
///
/// Falls back to writing in place when that isn't possible or wanted:
/// the target is a symlink (replacing it would break the link), the folder
/// doesn't allow new files, or the rename is refused (e.g. a read-only or
/// locked file). On Unix the original permissions are kept.
pub fn write_atomic(path: &Path, data: &[u8]) -> io::Result<()> {
    let meta = fs::symlink_metadata(path).ok();
    if meta.as_ref().is_some_and(|m| m.file_type().is_symlink() || has_other_links(m)) {
        return fs::write(path, data);
    }
    let dir = match path.parent() {
        Some(d) if !d.as_os_str().is_empty() => d,
        _ => Path::new("."),
    };
    let name = path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_else(|| "file".into());
    let tmp = dir.join(format!(".{name}.dedit-{}.tmp", std::process::id()));

    let written = (|| -> io::Result<()> {
        let mut f = File::create(&tmp)?;
        f.write_all(data)?;
        f.sync_all()
    })();
    if written.is_err() {
        let _ = fs::remove_file(&tmp);
        return fs::write(path, data);
    }
    #[cfg(unix)]
    if let Some(m) = &meta {
        let _ = fs::set_permissions(&tmp, m.permissions());
    }
    match fs::rename(&tmp, path) {
        Ok(()) => Ok(()),
        Err(rename_err) => {
            let _ = fs::remove_file(&tmp);
            fs::write(path, data).map_err(|_| rename_err)
        }
    }
}

/// A hard-linked file must be rewritten in place, or the other names would
/// keep the old contents.
#[cfg(unix)]
fn has_other_links(m: &fs::Metadata) -> bool {
    use std::os::unix::fs::MetadataExt;
    m.nlink() > 1
}
#[cfg(not(unix))]
fn has_other_links(_: &fs::Metadata) -> bool {
    false
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn every_byte_round_trips() {
        let mut all: Vec<u8> = (0..=255u8).collect();
        all.extend_from_slice(b"\r\nset NAME=Caf\xE9 \x93quoted\x94\r\n");
        let (s, enc) = decode(&all);
        assert_eq!(enc, Encoding::Windows1252);
        assert!(s.contains("Café") && s.contains('“'));
        assert_eq!(encode(&s, enc).unwrap(), all);
    }

    #[test]
    fn utf8_and_bom() {
        assert_eq!(decode("héllo".as_bytes()), ("héllo".to_string(), Encoding::Utf8));
        let b = b"\xEF\xBB\xBFabc";
        let (s, enc) = decode(b);
        assert_eq!((s.as_str(), enc), ("abc", Encoding::Utf8Bom));
        assert_eq!(encode(&s, enc).unwrap(), b.to_vec());
    }

    #[test]
    fn unencodable_char_reported() {
        assert_eq!(encode("ok € ✓", Encoding::Windows1252), Err('✓'));
    }

    #[test]
    fn atomic_write_replaces_and_cleans_up() {
        let dir = std::env::temp_dir().join(format!("dedit-textio-{}", std::process::id()));
        fs::create_dir_all(&dir).unwrap();
        let p = dir.join("Dockerfile");
        fs::write(&p, "old").unwrap();
        write_atomic(&p, b"new contents").unwrap();
        assert_eq!(fs::read(&p).unwrap(), b"new contents");
        write_atomic(&dir.join("fresh.txt"), b"x").unwrap();
        let names: Vec<_> = fs::read_dir(&dir).unwrap().map(|e| e.unwrap().file_name()).collect();
        assert_eq!(names.len(), 2, "temporary file left behind: {names:?}");
        fs::remove_dir_all(&dir).unwrap();
    }
}
