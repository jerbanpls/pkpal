// SPDX-License-Identifier: GPL-3.0-or-later
// The writer is from Recompia's launcher (zipout.rs, GPL-3.0-or-later); the reader is PKPal's.
//! The small zip of an exported save: stored or deflated files, no zip64, no encryption.

use flate2::read::DeflateDecoder;
use flate2::write::DeflateEncoder;
use flate2::{Compression, Crc};
use std::io::{Read, Write};
use std::path::{Component, Path};

/// Far above any save: a zip that claims more is not read.
pub(super) const LIMIT: u64 = 512 * 1024 * 1024;
const UTF8: u16 = 0x0800;
/// 1980-01-01.
const DOS_DATE: u16 = (1 << 5) | 1;

fn crc(data: &[u8]) -> u32 {
    let mut c = Crc::new();
    c.update(data);
    c.sum()
}

fn push16(b: &mut Vec<u8>, values: &[u16]) {
    values.iter().for_each(|v| b.extend_from_slice(&v.to_le_bytes()));
}

fn push32(b: &mut Vec<u8>, values: &[u32]) {
    values.iter().for_each(|v| b.extend_from_slice(&v.to_le_bytes()));
}

/// The archive of `entries` (name with forward slashes, contents).
pub(super) fn write(entries: &[(String, Vec<u8>)]) -> std::io::Result<Vec<u8>> {
    let too_big = || std::io::Error::other("too big for a zip");
    let (mut out, mut index) = (Vec::new(), Vec::new());
    for (name, data) in entries {
        let size = u32::try_from(data.len()).map_err(|_| too_big())?;
        let mut enc = DeflateEncoder::new(Vec::new(), Compression::default());
        enc.write_all(data)?;
        let packed = enc.finish()?;
        let offset = u32::try_from(out.len()).map_err(|_| too_big())?;
        let sums = [crc(data), packed.len() as u32, size];
        push32(&mut out, &[0x0403_4b50]);
        push16(&mut out, &[20, UTF8, 8, 0, DOS_DATE]);
        push32(&mut out, &sums);
        push16(&mut out, &[name.len() as u16, 0]);
        out.extend_from_slice(name.as_bytes());
        out.extend_from_slice(&packed);
        push32(&mut index, &[0x0201_4b50]);
        push16(&mut index, &[20, 20, UTF8, 8, 0, DOS_DATE]);
        push32(&mut index, &sums);
        push16(&mut index, &[name.len() as u16, 0, 0, 0, 0]);
        push32(&mut index, &[0, offset]);
        index.extend_from_slice(name.as_bytes());
    }
    let (start, length) = (out.len() as u32, index.len() as u32);
    out.extend_from_slice(&index);
    push32(&mut out, &[0x0605_4b50]);
    push16(&mut out, &[0, 0, entries.len() as u16, entries.len() as u16]);
    push32(&mut out, &[length, start]);
    push16(&mut out, &[0]);
    Ok(out)
}

fn number(zip: &[u8], at: usize, bytes: usize) -> Option<usize> {
    let part = zip.get(at..at.checked_add(bytes)?)?;
    Some(part.iter().rev().fold(0, |n, b| (n << 8) | *b as usize))
}

/// A name that stays inside the folder it is unpacked into, on every system.
fn safe(name: &str) -> bool {
    !name.contains(['\\', ':', '\0']) && Path::new(name).components().all(|c| matches!(c, Component::Normal(_)))
}

/// Every file of the archive, checked against its sum. None of them is written anywhere here; any doubt is an error.
pub(super) fn read(zip: &[u8]) -> Option<Vec<(String, Vec<u8>)>> {
    let end = (0..=zip.len().checked_sub(22)?).rev().take(0x10000 + 1).find(|&i| number(zip, i, 4) == Some(0x0605_4b50))?;
    let (count, mut at) = (number(zip, end + 10, 2)?, number(zip, end + 16, 4)?);
    let (mut out, mut total) = (Vec::new(), 0u64);
    for _ in 0..count {
        if number(zip, at, 4)? != 0x0201_4b50 {
            return None;
        }
        let (flags, method) = (number(zip, at + 8, 2)?, number(zip, at + 10, 2)?);
        let (sum, packed, size) = (number(zip, at + 16, 4)?, number(zip, at + 20, 4)?, number(zip, at + 24, 4)?);
        let (name_len, extra, comment) = (number(zip, at + 28, 2)?, number(zip, at + 30, 2)?, number(zip, at + 32, 2)?);
        let local = number(zip, at + 42, 4)?;
        let name = String::from_utf8(zip.get(at + 46..at + 46 + name_len)?.to_vec()).ok()?;
        at += 46 + name_len + extra + comment;
        total += size as u64;
        if flags & 1 != 0 || total > LIMIT || number(zip, local, 4)? != 0x0403_4b50 {
            return None;
        }
        if name.ends_with('/') {
            continue;
        }
        if !safe(&name) {
            return None;
        }
        let start = local + 30 + number(zip, local + 26, 2)? + number(zip, local + 28, 2)?;
        let body = zip.get(start..start.checked_add(packed)?)?;
        let data = match method {
            0 => body.to_vec(),
            8 => {
                let mut data = Vec::new();
                DeflateDecoder::new(body).take(size as u64 + 1).read_to_end(&mut data).ok()?;
                data
            }
            _ => return None,
        };
        if data.len() != size || crc(&data) as usize != sum {
            return None;
        }
        out.push((name, data));
    }
    Some(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn what_is_written_reads_back_and_damage_or_an_escaping_name_does_not() {
        let files = vec![("save/a".to_string(), b"abcabcabc".to_vec()), ("b".to_string(), Vec::new())];
        let zip = write(&files).unwrap();
        assert_eq!(read(&zip).unwrap(), files);
        assert!(read(&zip[..zip.len() - 3]).is_none());
        let mut bad = zip.clone();
        bad[36] ^= 0xff;
        assert!(read(&bad).is_none());
        for name in ["../x", "/x", "a/../../x", "a\\b", "c:x"] {
            assert!(read(&write(&[(name.to_string(), vec![1])]).unwrap()).is_none(), "{name}");
        }
    }
}
