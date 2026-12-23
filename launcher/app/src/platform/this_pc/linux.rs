// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Linux: /proc, /sys and the C library.

use super::unix::{addresses, Address, IF_ETHERNET};
use super::{Adapter, GetInstanceProcAddr, Processor, VulkanLoader, IF_LOOPBACK, IF_PPP, IF_TUNNEL, IF_WIFI, NO_ENTRY_POINT};
use std::collections::HashMap;
use std::path::Path;

pub use super::unix::free_space;

pub const VULKAN_LOADER: &str = "libvulkan.so.1";

pub fn adapters() -> Vec<Adapter> {
    let routes = default_routes(&std::fs::read_to_string("/proc/net/route").unwrap_or_default());
    let adapter = |Address { interface, ip, up, loopback }: Address| {
        let (if_type, description) = kind(&interface, loopback);
        let route = routes.get(&interface).copied();
        Adapter { friendly_name: interface, description: description.into(), if_type, up, ip, has_gateway: route.is_some(), metric: route.unwrap_or(0), public: None }
    };
    addresses().into_iter().map(adapter).collect()
}

/// /proc/net/route: interface -> lowest metric of its default routes (destination and mask 0).
fn default_routes(text: &str) -> HashMap<String, u32> {
    let mut out: HashMap<String, u32> = HashMap::new();
    for l in text.lines().skip(1) {
        let f: Vec<&str> = l.split_whitespace().collect();
        if f.len() >= 8 && f[1] == "00000000" && f[7] == "00000000" {
            let metric = f[6].parse().unwrap_or(0);
            let m = out.entry(f[0].to_string()).or_insert(metric);
            *m = (*m).min(metric);
        }
    }
    out
}

/// (IfType, description): what kind of link the interface is, from its name and sysfs.
fn kind(name: &str, loopback: bool) -> (u32, &'static str) {
    let sys = Path::new("/sys/class/net").join(name);
    let ty: u32 = std::fs::read_to_string(sys.join("type")).ok().and_then(|t| t.trim().parse().ok()).unwrap_or(1);
    let driver = std::fs::read_link(sys.join("device").join("driver")).ok().and_then(|p| p.file_name().map(|n| n.to_string_lossy().to_string())).unwrap_or_default();
    if loopback || ty == 772 {
        (IF_LOOPBACK, "loopback")
    } else if name.starts_with("tailscale") {
        (IF_TUNNEL, "Tailscale")
    } else if name.starts_with("zt") {
        (IF_ETHERNET, "ZeroTier")
    } else if name.starts_with("ham") {
        (IF_ETHERNET, "Hamachi")
    } else if driver == "rndis_host" || driver == "ipheth" {
        (IF_ETHERNET, "USB-tethered phone (rndis)")
    } else if ty == 512 {
        (IF_PPP, "PPP link")
    } else if sys.join("tun_flags").exists() || matches!(ty, 65534 | 768 | 769 | 776 | 778 | 823) {
        // tun/tap, WireGuard (no link-layer header), IP-in-IP, sit, GRE
        (IF_TUNNEL, "VPN or tunnel")
    } else if sys.join("wireless").exists() || sys.join("phy80211").exists() {
        (IF_WIFI, "Wi-Fi")
    } else if std::fs::canonicalize(&sys).map(|p| p.to_string_lossy().contains("/virtual/")).unwrap_or(false) {
        // bridges and veth pairs of Docker, Podman, libvirt (virbr0), LXC
        (IF_ETHERNET, "virtual bridge (pseudo-interface)")
    } else {
        (IF_ETHERNET, "Ethernet")
    }
}

pub fn memory_total() -> Option<u64> {
    meminfo_kb(&std::fs::read_to_string("/proc/meminfo").ok()?, "MemTotal").map(|kb| kb * 1024)
}

/// A `/proc/meminfo` value: `MemTotal:  16351904 kB` -> 16351904.
fn meminfo_kb(text: &str, key: &str) -> Option<u64> {
    text.lines().find_map(|l| l.strip_prefix(key)?.strip_prefix(':')?.split_whitespace().next()?.parse().ok())
}

pub fn processor() -> Processor {
    cpuinfo(&std::fs::read_to_string("/proc/cpuinfo").unwrap_or_default())
}

/// The first processor in `/proc/cpuinfo` ("model name", "microcode : 0x12b").
fn cpuinfo(text: &str) -> Processor {
    let field = |key: &str| {
        text.lines().find_map(|l| {
            let (k, v) = l.split_once(':')?;
            (k.trim() == key).then(|| v.trim().to_string())
        })
    };
    let microcode = field("microcode").and_then(|m| u32::from_str_radix(m.trim_start_matches("0x"), 16).ok());
    Processor { brand: field("model name"), microcode }
}

pub fn program_running(name: &str) -> bool {
    std::fs::read_dir("/proc")
        .map(|rd| rd.flatten().any(|e| std::fs::read_to_string(e.path().join("comm")).map(|c| c.trim() == name).unwrap_or(false)))
        .unwrap_or(false)
}

pub fn vulkan_loader() -> Result<VulkanLoader, String> {
    // SAFETY: the names are NUL-terminated, and the symbol has the type the Vulkan specification gives it
    unsafe {
        let lib = libc::dlopen(c"libvulkan.so.1".as_ptr(), libc::RTLD_NOW | libc::RTLD_LOCAL);
        if lib.is_null() {
            let err = libc::dlerror();
            return Err(if err.is_null() { "not found".into() } else { std::ffi::CStr::from_ptr(err).to_string_lossy().into_owned() });
        }
        let entry = libc::dlsym(lib, c"vkGetInstanceProcAddr".as_ptr());
        if entry.is_null() {
            return Err(NO_ENTRY_POINT.into());
        }
        Ok(VulkanLoader { get_instance_proc_addr: std::mem::transmute::<*mut libc::c_void, GetInstanceProcAddr>(entry) })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_lowest_default_route_of_an_interface_counts() {
        let routes = default_routes(
            "Iface\tDestination\tGateway\tFlags\tRefCnt\tUse\tMetric\tMask\tMTU\tWindow\tIRTT\n\
             eth0\t00000000\t010200C0\t0003\t0\t0\t600\t00000000\t0\t0\t0\n\
             eth0\t00000000\t010200C0\t0003\t0\t0\t100\t00000000\t0\t0\t0\n\
             br0\t000200C0\t00000000\t0001\t0\t0\t50\t00FFFFFF\t0\t0\t0\n",
        );
        assert_eq!(routes, HashMap::from([("eth0".to_string(), 100)]));
    }

    #[test]
    fn memory_and_processor_are_read_from_their_texts() {
        assert_eq!(meminfo_kb("MemTotal:       16351904 kB\nMemFree: 1 kB\n", "MemTotal"), Some(16351904));
        assert_eq!(meminfo_kb("MemFree: 1 kB\n", "MemTotal"), None);
        let text = "processor\t: 0\nmodel name\t: First CPU\nmicrocode\t: 0x12b\n\nprocessor\t: 1\nmodel name\t: Second CPU\n";
        assert_eq!(cpuinfo(text), Processor { brand: Some("First CPU".into()), microcode: Some(0x12B) });
        assert_eq!(cpuinfo(""), Processor::default());
    }

    #[test]
    fn this_very_program_is_found_running() {
        let name = std::fs::read_to_string("/proc/self/comm").unwrap();
        assert!(program_running(name.trim()));
    }
}
