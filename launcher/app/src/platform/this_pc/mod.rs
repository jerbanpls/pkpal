// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Plain facts about this PC: network adapters, memory, free space, processor, running programs, the graphics loader.
//! Each call reads them anew, from any thread, and changes nothing. What cannot be read is `None`, empty or `false`.
//! The folder stands on its own (std, `libc` or the `windows` crate), so that another program can take it over as it is. `system` is
//! the file of this system; what needs no system is here, with its tests.

use std::net::Ipv4Addr;
use std::path::Path;

#[cfg_attr(windows, path = "windows.rs")]
#[cfg_attr(target_os = "macos", path = "macos.rs")]
#[cfg_attr(not(any(windows, target_os = "macos")), path = "linux.rs")]
mod system;
#[cfg(unix)]
mod unix;

/// `adapters() -> Vec<Adapter>`: one entry for each IPv4 address of each adapter.
pub use system::adapters;
/// `free_space(dir: &Path) -> Option<u64>`: bytes this user may still write on the drive that holds `dir`, which need not exist yet.
pub use system::free_space;
/// `program_running(name: &str) -> bool`: a process whose program file has this name runs now.
pub use system::program_running;
/// `vulkan_loader() -> Result<VulkanLoader, String>`: loads the loader, or says why the system could not. `VULKAN_LOADER`: its file name.
/// `DRAWS_WITH_VULKAN`: false where the game brings its own way to the graphics (Metal), so there is no loader to look for.
pub use system::{vulkan_loader, DRAWS_WITH_VULKAN, VULKAN_LOADER};

/// Adapter types with a meaning of their own (IANA ifType).
pub const IF_PPP: u32 = 23;
pub const IF_LOOPBACK: u32 = 24;
pub const IF_WIFI: u32 = 71;
pub const IF_TUNNEL: u32 = 131;

/// One IPv4 address on one adapter.
#[derive(Clone, Debug)]
pub struct Adapter {
    /// The name the player sees in the system's settings.
    pub friendly_name: String,
    /// The maker's name, or what kind of link it is.
    pub description: String,
    pub if_type: u32,
    pub up: bool,
    pub ip: Ipv4Addr,
    /// The adapter has an IPv4 default gateway.
    pub has_gateway: bool,
    /// Lower wins; only compared between adapters with a gateway.
    pub metric: u32,
    /// Windows treats a network on this adapter as Public. None: not known, or a system without such a state.
    pub public: Option<bool>,
}

/// Memory in bytes.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Memory {
    /// What the system, or the group of programs this one is held in (a container), can use.
    pub total: u64,
    /// What programs can still take now, files the system only keeps in memory for speed among it.
    pub free: u64,
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct Processor {
    pub brand: Option<String>,
    /// The microcode revision that runs now.
    pub microcode: Option<u32>,
}

/// vkGetInstanceProcAddr
pub type GetInstanceProcAddr = unsafe extern "system" fn(*mut std::ffi::c_void, *const u8) -> *mut std::ffi::c_void;

/// The Vulkan loader. It stays loaded until the program ends: unloading it can unload a driver that still has threads running.
#[cfg_attr(target_os = "macos", allow(dead_code))]
pub struct VulkanLoader {
    pub get_instance_proc_addr: GetInstanceProcAddr,
}

#[cfg(not(target_os = "macos"))]
const NO_ENTRY_POINT: &str = "it has no vkGetInstanceProcAddr";

pub fn memory() -> Option<Memory> {
    system::memory().filter(|m| m.total > 0)
}

/// The same, with what programs have reserved but not used counted as free: only Windows takes that off.
pub fn memory_with_reserved() -> Option<Memory> {
    #[cfg(windows)]
    return system::memory_with_reserved().filter(|m| m.total > 0);
    #[cfg(not(windows))]
    memory()
}

/// The first processor.
pub fn processor() -> Processor {
    let Processor { brand, microcode } = system::processor();
    Processor { brand: brand.map(|b| b.trim().to_string()).filter(|b| !b.is_empty()), microcode: microcode.filter(|&m| m != 0) }
}

/// `dir`, or the nearest folder above it that exists.
fn existing_folder(dir: &Path) -> Option<&Path> {
    dir.ancestors().find(|d| d.is_dir())
}

/// The revision in the registry's `Update Revision`. Microsoft does not describe it; seen are the eight bytes of the processor's register
/// IA32_BIOS_SIGN_ID, which has the revision in its upper half, and the revision alone.
#[cfg(any(windows, test))]
fn microcode_revision(bytes: &[u8]) -> Option<u32> {
    let revision = match bytes.len() {
        4 => bytes,
        8 => &bytes[4..],
        _ => return None,
    };
    Some(u32::from_le_bytes(revision.try_into().ok()?))
}

/// A GUID as Windows writes it: {8-4-4-4-12}.
#[cfg(any(windows, test))]
fn guid_text(guid: u128) -> String {
    let hex = format!("{guid:032x}");
    format!("{{{}-{}-{}-{}-{}}}", &hex[..8], &hex[8..12], &hex[12..16], &hex[16..20], &hex[20..])
}

/// Whether the adapter `id` has a Public network. `networks`: the adapter of each network, and whether that network is Public.
#[cfg(any(windows, test))]
fn on_public_network(id: &str, networks: &[(String, bool)]) -> Option<bool> {
    networks.iter().filter(|(adapter, _)| adapter.eq_ignore_ascii_case(id)).map(|(_, public)| *public).reduce(|a, b| a || b)
}

/// The same file name, as Windows sees it.
#[cfg(any(windows, test))]
fn same_file_name(a: &str, b: &str) -> bool {
    a.to_lowercase() == b.to_lowercase()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn microcode_is_read_from_four_or_eight_bytes() {
        assert_eq!(microcode_revision(&[0, 0, 0, 0, 0x2B, 1, 0, 0]), Some(0x12B));
        assert_eq!(microcode_revision(&[0x2B, 1, 0, 0]), Some(0x12B));
        assert_eq!(microcode_revision(&[0; 8]), Some(0)); // `processor` makes None of it
        assert_eq!(microcode_revision(&[]), None);
        assert_eq!(microcode_revision(&[1; 7]), None);
    }

    #[test]
    fn an_adapter_is_public_with_one_public_network() {
        let id = guid_text(0x00c1_ab02_0304_4506_8708_090a_0b0c_0d0e);
        assert_eq!(id, "{00c1ab02-0304-4506-8708-090a0b0c0d0e}");
        let networks = |public: &[bool]| public.iter().map(|p| (id.to_uppercase(), *p)).collect::<Vec<_>>();
        assert_eq!(on_public_network(&id, &networks(&[false, true, false])), Some(true));
        assert_eq!(on_public_network(&id, &networks(&[false])), Some(false));
        assert_eq!(on_public_network(&id, &networks(&[])), None);
        assert_eq!(on_public_network("{other}", &networks(&[true])), None);
    }

    #[test]
    fn program_names_are_compared_whole_and_without_case() {
        assert!(same_file_name("PKP.EXE", "pkp.exe"));
        assert!(!same_file_name("mypkp.exe", "pkp.exe"));
        assert!(!same_file_name("pkp", "pkp.exe"));
    }

    #[test]
    fn free_space_is_that_of_the_nearest_folder() {
        let dir = std::env::temp_dir();
        assert_eq!(existing_folder(&dir.join("pkp-no-such-folder/a/b")), Some(dir.as_path()));
        assert_eq!(existing_folder(Path::new("pkp-no-such-folder/a")), None);
        assert!(free_space(&dir.join("pkp-no-such-folder/a")).is_some());
    }

    #[test]
    fn this_pc_has_memory() {
        assert!(memory().is_some_and(|m| 0 < m.free && m.free <= m.total));
    }

    #[test]
    fn no_program_has_this_name() {
        assert!(!program_running("pkp-no-such-program"));
    }
}
