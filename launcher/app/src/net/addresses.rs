// SPDX-License-Identifier: GPL-3.0-or-later
// From Recompia's launcher (GPL-3.0-or-later); PKPal changed the result's form.
//! Which of this PC's addresses another player can use, from `platform::this_pc::adapters()`. Asks nobody outside this PC.
//! A PC has many addresses and most are of no use to a visitor. `home` holds those of real network cards, the one with the way to the
//! internet first. `overlay` holds those of the services friends use to reach each other over the internet. The rest is logged with the
//! reason, so that a log explains a missing address.

use crate::platform::this_pc::{self, Adapter, IF_LOOPBACK, IF_PPP, IF_TUNNEL, IF_WIFI};
use crate::{i18n, log, Result};

#[derive(Clone, Debug, PartialEq)]
pub struct Address {
    pub ip: std::net::Ipv4Addr,
    /// The adapter's name, or the service: "Wi-Fi", "Tailscale".
    pub via: String,
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct Addresses {
    /// For players in the same home, the best first.
    pub home: Vec<Address>,
    /// Of services that join homes (Tailscale, ZeroTier and such).
    pub overlay: Vec<Address>,
    /// A sentence when players may not get through, such as a network Windows treats as public.
    pub warning: Option<String>,
}

#[derive(Debug, PartialEq)]
enum Class {
    Home,
    Overlay(&'static str),
    Skip(&'static str),
}

fn name_of(a: &Adapter) -> String {
    if a.friendly_name.is_empty() { a.description.clone() } else { a.friendly_name.clone() }
}

fn has_any(hay: &str, needles: &[&str]) -> bool {
    needles.iter().any(|n| hay.contains(n))
}

fn classify(a: &Adapter) -> Class {
    let text = format!("{} {}", a.friendly_name, a.description).to_ascii_lowercase();
    let o = a.ip.octets();
    if !a.up {
        return Class::Skip("adapter is down");
    }
    if a.ip.is_loopback() || a.if_type == IF_LOOPBACK {
        return Class::Skip("loopback");
    }
    if a.ip.is_link_local() {
        return Class::Skip("link-local (169.254), no DHCP answer");
    }
    if a.ip.is_unspecified() {
        return Class::Skip("no address");
    }
    // before the VPN test below: some of these call themselves "VPN", yet they are how such groups reach each other
    for (word, service) in [("tailscale", "Tailscale"), ("zerotier", "ZeroTier"), ("radmin", "Radmin VPN"), ("hamachi", "Hamachi")] {
        if text.contains(word) {
            return Class::Overlay(service);
        }
    }
    if has_any(&text, &["rndis", "remote ndis", "apple mobile device", "iphone", "android", "tether"]) {
        return Class::Skip("USB-tethered phone");
    }
    // iPhone Personal Hotspot range over a wired (USB) link; a PC that joined it over Wi-Fi is a real, if tiny, LAN
    if o[0] == 172 && o[1] == 20 && o[2] == 10 && o[3] < 16 && a.if_type != IF_WIFI {
        return Class::Skip("USB-tethered phone");
    }
    let virtual_ones = ["vethernet", "hyper-v", "wsl", "virtualbox", "vmware", "vmnet", "host-only", "docker", "npcap", "loopback adapter", "bluetooth", "pseudo", "wi-fi direct", "hosted network"];
    if has_any(&text, &virtual_ones) {
        return Class::Skip("virtual adapter");
    }
    let tunnels = ["wintun", "tap-windows", "tap adapter", "openvpn", "wireguard", "nordlynx", "vpn", "anyconnect", "globalprotect", "fortinet", "tun0", "utun"];
    if has_any(&text, &tunnels) || a.if_type == IF_PPP || a.if_type == IF_TUNNEL {
        return Class::Skip("VPN or tunnel adapter");
    }
    Class::Home
}

/// Sort key, smaller first: default-route holders, then RFC 1918 before other ranges, then lower metric, then address.
fn home_key(a: &Adapter) -> (bool, bool, u32, u32) {
    (!a.has_gateway, !a.ip.is_private(), if a.has_gateway { a.metric } else { u32::MAX }, u32::from(a.ip))
}

/// Pure ranking; the second value: the addresses not offered, for the log.
fn rank(adapters: &[Adapter]) -> (Addresses, Vec<String>) {
    let mut found = Addresses::default();
    let mut home: Vec<&Adapter> = Vec::new();
    let mut skipped = Vec::new();
    for a in adapters {
        match classify(a) {
            Class::Home => home.push(a),
            Class::Overlay(service) => found.overlay.push(Address { ip: a.ip, via: service.into() }),
            // an adapter that is down or empty is not worth a line
            Class::Skip(why) if a.up && !a.ip.is_unspecified() => skipped.push(format!("not offered: {} on {} ({why})", a.ip, name_of(a))),
            Class::Skip(_) => (),
        }
    }
    home.sort_by_key(|a| home_key(a));
    if home.first().is_some_and(|a| a.public == Some(true)) {
        found.warning = Some(i18n::t("net.public_network").into());
    }
    found.home = home.iter().map(|a| Address { ip: a.ip, via: name_of(a) }).collect();
    (found, skipped)
}

pub fn read() -> Result<Addresses> {
    let (found, skipped) = rank(&this_pc::adapters());
    for line in skipped {
        log::line("net", &line);
    }
    Ok(found)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::net::Ipv4Addr;

    fn adapter(desc: &str, ip: [u8; 4]) -> Adapter {
        Adapter { friendly_name: String::new(), description: desc.into(), if_type: 6, up: true, ip: Ipv4Addr::from(ip), has_gateway: false, metric: 0, public: None }
    }

    #[test]
    fn virtual_lans_are_offered_and_other_vpns_are_not() {
        let (found, skipped) = rank(&[
            adapter("Radmin VPN Ethernet Adapter", [192, 0, 2, 3]),
            adapter("Tailscale Tunnel", [192, 0, 2, 7]),
            adapter("WireGuard Tunnel", [198, 51, 100, 2]),
        ]);
        let via: Vec<&str> = found.overlay.iter().map(|o| o.via.as_str()).collect();
        assert_eq!((via, found.home.len(), skipped.len()), (vec!["Radmin VPN", "Tailscale"], 0, 1));
    }

    #[test]
    fn the_way_to_the_internet_comes_first_and_only_it_warns() {
        for (first, second) in [(None, Some(true)), (Some(true), Some(false))] {
            let (found, _) = rank(&[
                Adapter { public: second, ..adapter("Second", [198, 51, 100, 5]) },
                Adapter { public: first, has_gateway: true, ..adapter("First", [192, 0, 2, 5]) },
            ]);
            assert_eq!([&found.home[0].via, &found.home[1].via], ["First", "Second"]);
            assert_eq!(found.warning.is_some(), first == Some(true));
        }
    }
}
