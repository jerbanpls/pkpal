// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! macOS: sysctl, libproc and the C library.

use super::unix::{addresses, Address, IF_ETHERNET};
use super::{Adapter, Processor, VulkanLoader, IF_LOOPBACK, IF_TUNNEL};
use std::ffi::{c_void, CStr};
use std::net::{IpAddr, Ipv4Addr, UdpSocket};

pub use super::unix::free_space;

pub const VULKAN_LOADER: &str = "libvulkan.1.dylib";

pub fn adapters() -> Vec<Adapter> {
    let outward = outward_address();
    let addresses = addresses();
    let outward = addresses.iter().find(|a| Some(a.ip) == outward).map(|a| a.interface.clone());
    let adapter = |Address { interface, ip, up, loopback }: Address| {
        let if_type = if loopback {
            IF_LOOPBACK
        } else if interface.starts_with("utun") {
            IF_TUNNEL
        } else {
            IF_ETHERNET
        };
        let has_gateway = outward.as_ref() == Some(&interface);
        Adapter { friendly_name: interface, description: String::new(), if_type, up, ip, has_gateway, metric: 0, public: None }
    };
    addresses.into_iter().map(adapter).collect()
}

/// This PC's address on the way to the internet. Connecting a UDP socket sends nothing: the system only picks the route. The other end
/// is an address kept for documentation (RFC 5737), which no local network has.
fn outward_address() -> Option<Ipv4Addr> {
    let socket = UdpSocket::bind((Ipv4Addr::UNSPECIFIED, 0)).ok()?;
    socket.connect((Ipv4Addr::new(192, 0, 2, 1), 9)).ok()?;
    match socket.local_addr().ok()?.ip() {
        IpAddr::V4(ip) => Some(ip),
        IpAddr::V6(_) => None,
    }
}

/// The value of `name`, in at most `N` bytes, and how many it has.
fn sysctl<const N: usize>(name: &CStr) -> Option<([u8; N], usize)> {
    let mut value = [0u8; N];
    let mut len = N;
    // SAFETY: name is NUL-terminated and len says how much value holds
    let rc = unsafe { libc::sysctlbyname(name.as_ptr(), value.as_mut_ptr().cast::<c_void>(), &mut len, std::ptr::null_mut(), 0) };
    (rc == 0).then_some((value, len))
}

pub fn memory_total() -> Option<u64> {
    sysctl::<8>(c"hw.memsize").filter(|(_, len)| *len == 8).map(|(value, _)| u64::from_ne_bytes(value))
}

pub fn processor() -> Processor {
    let brand = sysctl::<256>(c"machdep.cpu.brand_string").and_then(|(value, _)| Some(CStr::from_bytes_until_nul(&value).ok()?.to_string_lossy().into_owned()));
    Processor { brand, microcode: None }
}

pub fn program_running(name: &str) -> bool {
    // SAFETY: without a buffer the call only counts
    let count = unsafe { libc::proc_listallpids(std::ptr::null_mut(), 0) };
    let mut pids: Vec<libc::pid_t> = vec![0; usize::try_from(count).unwrap_or(0) + 64]; // room for processes that start meanwhile
    let size = std::mem::size_of_val(pids.as_slice()) as i32;
    // SAFETY: size is that of the buffer
    let count = unsafe { libc::proc_listallpids(pids.as_mut_ptr().cast::<c_void>(), size) };
    pids.truncate(usize::try_from(count).unwrap_or(0));
    pids.into_iter().any(|pid| {
        let mut text = [0u8; 64];
        // SAFETY: the size is that of the buffer; the answer is the length of the name
        let len = unsafe { libc::proc_name(pid, text.as_mut_ptr().cast::<c_void>(), text.len() as u32) };
        usize::try_from(len).is_ok_and(|len| text.get(..len) == Some(name.as_bytes()))
    })
}

pub fn vulkan_loader() -> Result<VulkanLoader, String> {
    Err("the game draws through Metal on a Mac".into())
}
