// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! An own server for Cloud Islands: `[net] cloud_server`, `cloud_storage_port`, `cloud_ca`. Whether it is used is
//! `Config::cloud_islands`; accounts and passkeys are not in this launcher.

use crate::players::settings::{self, File, Key};
use crate::{Error, Result};
use std::io::Read;
use std::net::Ipv4Addr;
use std::path::{Path, PathBuf};

#[derive(Clone, Debug, Default, PartialEq)]
pub struct Server {
    /// IPv4; empty: none.
    pub address: String,
    pub storage_port: Option<u16>,
    /// The server's own certificate, when it has one.
    pub certificate: Option<PathBuf>,
}

const ADDRESS: Key = Key(File::Game, "net", "cloud_server");
const PORT: Key = Key(File::Game, "net", "cloud_storage_port");
const CERTIFICATE: Key = Key(File::Game, "net", "cloud_ca");

pub fn read(game_dir: &Path) -> Result<Server> {
    let get = |key| Ok::<_, Error>(settings::get(game_dir, key)?.unwrap_or_default().trim().to_string());
    let certificate = get(CERTIFICATE)?;
    Ok(Server {
        address: get(ADDRESS)?,
        storage_port: get(PORT)?.parse().ok(),
        certificate: (!certificate.is_empty()).then(|| PathBuf::from(certificate)),
    })
}

fn check(server: &Server) -> Result<()> {
    if !server.address.is_empty() && server.address.parse::<Ipv4Addr>().is_err() {
        return Err(super::bad_address(&server.address));
    }
    if let Some(file) = &server.certificate {
        if !file.is_file() {
            return Err(Error::new("net.no_certificate").with("file", file.display()));
        }
        if !is_binary_certificate(file) {
            return Err(Error::new("net.bad_certificate").with("file", file.display()));
        }
    }
    Ok(())
}

/// DER: 30 82, the length of the rest in two bytes, the rest. The game reads no other form; the text form (PEM) of the same certificate
/// would only fail in the game, without a word.
fn is_binary_certificate(file: &Path) -> bool {
    let Ok(mut file) = std::fs::File::open(file) else { return false };
    let mut head = [0u8; 4];
    file.read_exact(&mut head).is_ok()
        && head[..2] == [0x30, 0x82]
        && file.metadata().is_ok_and(|m| m.len() == 4 + u64::from(u16::from_be_bytes([head[2], head[3]])))
}

/// Err when the address or the certificate is none; nothing is written then.
pub fn write(game_dir: &Path, server: &Server) -> Result<()> {
    check(server)?;
    let port = server.storage_port.map(|p| p.to_string());
    let certificate = server.certificate.as_ref().map(|c| c.to_string_lossy().replace('\\', "/"));
    let address = Some(server.address.as_str()).filter(|a| !a.is_empty());
    settings::set(game_dir, &[(ADDRESS, address), (PORT, port.as_deref()), (CERTIFICATE, certificate.as_deref())])
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_an_address_and_a_certificate_that_is_there_pass() {
        let server = |address: &str, certificate: Option<&str>| Server { address: address.into(), storage_port: None, certificate: certificate.map(PathBuf::from) };
        assert!(check(&server("", None)).is_ok() && check(&server("192.0.2.10", None)).is_ok());
        assert!(check(&server("my.server", None)).is_err() && check(&server("192.0.2.10:80", None)).is_err());
        assert!(check(&server("192.0.2.10", Some("no/such/ca.der"))).is_err());
    }

    #[test]
    fn only_a_whole_binary_certificate_passes() {
        let dir = crate::fsutil::TestDir::new("cloud-ca");
        let whole = [&[0x30, 0x82, 0x01, 0x04][..], &[0; 0x104]].concat();
        let text = b"-----BEGIN CERTIFICATE-----\nMIIB\n-----END CERTIFICATE-----\n";
        for (content, good) in [(&whole[..], true), (&whole[..100], false), (&text[..], false), (&[][..], false)] {
            let file = dir.join("ca.der");
            std::fs::write(&file, content).unwrap();
            assert_eq!(check(&Server { certificate: Some(file), ..Server::default() }).is_ok(), good, "{} bytes", content.len());
        }
    }
}
