// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! What Linux and macOS answer the same way.

use std::net::Ipv4Addr;
use std::path::Path;

/// Ethernet, for every adapter that is nothing special (IANA ifType).
pub const IF_ETHERNET: u32 = 6;

/// One IPv4 address and the interface that has it.
pub struct Address {
    pub interface: String,
    pub ip: Ipv4Addr,
    pub up: bool,
    pub loopback: bool,
}

/// The IPv4 addresses of all interfaces (getifaddrs).
pub fn addresses() -> Vec<Address> {
    let mut out = Vec::new();
    // SAFETY: getifaddrs hands out a list that stays valid until freeifaddrs; only AF_INET entries are read as sockaddr_in
    unsafe {
        let mut list: *mut libc::ifaddrs = std::ptr::null_mut();
        if libc::getifaddrs(&mut list) != 0 {
            return out;
        }
        let mut p = list;
        while !p.is_null() {
            let a = &*p;
            p = a.ifa_next;
            if a.ifa_addr.is_null() || (*a.ifa_addr).sa_family as i32 != libc::AF_INET {
                continue;
            }
            let has = |flag: i32| a.ifa_flags as i32 & flag != 0;
            out.push(Address {
                interface: std::ffi::CStr::from_ptr(a.ifa_name).to_string_lossy().into_owned(),
                ip: Ipv4Addr::from(u32::from_be((*(a.ifa_addr as *const libc::sockaddr_in)).sin_addr.s_addr)),
                up: has(libc::IFF_UP) && has(libc::IFF_RUNNING),
                loopback: has(libc::IFF_LOOPBACK),
            });
        }
        libc::freeifaddrs(list);
    }
    out
}

pub fn free_space(dir: &Path) -> Option<u64> {
    use std::os::unix::ffi::OsStrExt;
    let folder = std::ffi::CString::new(super::existing_folder(dir)?.as_os_str().as_bytes()).ok()?;
    // SAFETY: folder is NUL-terminated and s is a valid out pointer for the call
    let mut s: libc::statvfs = unsafe { std::mem::zeroed() };
    (unsafe { libc::statvfs(folder.as_ptr(), &mut s) } == 0).then(|| s.f_bavail as u64 * s.f_frsize as u64)
}
