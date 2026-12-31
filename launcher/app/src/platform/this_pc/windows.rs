// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Windows: the system's own functions through the `windows` crate.

use super::{guid_text, microcode_revision, on_public_network, same_file_name, Adapter, GetInstanceProcAddr, Memory, Processor, VulkanLoader, NO_ENTRY_POINT};
use std::net::Ipv4Addr;
use std::path::Path;
use windows::core::{s, w, Result, HSTRING, PCWSTR, PWSTR};
use windows::Win32::Foundation::{CloseHandle, ERROR_BUFFER_OVERFLOW, ERROR_SUCCESS, HANDLE};
use windows::Win32::NetworkManagement::IpHelper::{
    GetAdaptersAddresses, GAA_FLAG_INCLUDE_GATEWAYS, GAA_FLAG_SKIP_ANYCAST, GAA_FLAG_SKIP_DNS_SERVER, GAA_FLAG_SKIP_MULTICAST, IP_ADAPTER_ADDRESSES_LH,
};
use windows::Win32::NetworkManagement::Ndis::IfOperStatusUp;
use windows::Win32::Networking::NetworkListManager::{INetworkConnection, INetworkListManager, NetworkListManager, NLM_NETWORK_CATEGORY_PUBLIC};
use windows::Win32::Networking::WinSock::{AF_INET, SOCKADDR_IN, SOCKET_ADDRESS};
use windows::Win32::Storage::FileSystem::GetDiskFreeSpaceExW;
use windows::Win32::System::Com::{CoCreateInstance, CoInitializeEx, CoUninitialize, CLSCTX_ALL, COINIT_MULTITHREADED};
use windows::Win32::System::Diagnostics::ToolHelp::{CreateToolhelp32Snapshot, Process32FirstW, Process32NextW, PROCESSENTRY32W, TH32CS_SNAPPROCESS};
use windows::Win32::System::LibraryLoader::{GetProcAddress, LoadLibraryExW, LOAD_LIBRARY_SEARCH_SYSTEM32};
use windows::Win32::System::Registry::{RegGetValueW, HKEY_LOCAL_MACHINE, RRF_RT_ANY};
use windows::Win32::System::SystemInformation::{GlobalMemoryStatusEx, MEMORYSTATUSEX};

pub const VULKAN_LOADER: &str = "vulkan-1.dll";
pub const DRAWS_WITH_VULKAN: bool = true;

pub fn adapters() -> Vec<Adapter> {
    let networks = networks().unwrap_or_default();
    let list = adapter_list();
    let mut out = Vec::new();
    let mut next: *const IP_ADAPTER_ADDRESSES_LH = if list.is_empty() { std::ptr::null() } else { list.as_ptr().cast() };
    // SAFETY: every chain ends with a null pointer, and what the pointers lead to lies in `list` too
    unsafe {
        while let Some(a) = next.as_ref() {
            next = a.Next;
            let (friendly_name, description) = (text(a.FriendlyName), text(a.Description));
            let public = a.AdapterName.to_string().ok().and_then(|id| on_public_network(&id, &networks));
            let mut has_gateway = false;
            let mut gateway = a.FirstGatewayAddress.as_ref();
            while let Some(g) = gateway {
                has_gateway |= ipv4(&g.Address).is_some();
                gateway = g.Next.as_ref();
            }
            let mut address = a.FirstUnicastAddress.as_ref();
            while let Some(u) = address {
                address = u.Next.as_ref();
                let Some(ip) = ipv4(&u.Address) else { continue };
                out.push(Adapter {
                    friendly_name: friendly_name.clone(),
                    description: description.clone(),
                    if_type: a.IfType,
                    up: a.OperStatus == IfOperStatusUp,
                    ip,
                    has_gateway,
                    metric: a.Ipv4Metric,
                    public,
                });
            }
        }
    }
    out
}

/// What GetAdaptersAddresses writes, in 8-byte steps because it holds pointers; empty when it fails.
fn adapter_list() -> Vec<u64> {
    const TRIES: usize = 4;
    let mut size: u32 = 15 * 1024; // Microsoft's advice; a second try is rare with it
    let flags = GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    for _ in 0..TRIES {
        let mut list = vec![0u64; size.div_ceil(8) as usize];
        // SAFETY: the list has at least `size` bytes; when that is too few, `size` is what it takes by now
        let rc = unsafe { GetAdaptersAddresses(AF_INET.0.into(), flags, None, Some(list.as_mut_ptr().cast()), &mut size) };
        if rc == ERROR_SUCCESS.0 {
            return list;
        }
        if rc != ERROR_BUFFER_OVERFLOW.0 {
            break;
        }
    }
    Vec::new()
}

/// SAFETY: `s` is null or a NUL-terminated text.
unsafe fn text(s: PWSTR) -> String {
    if s.is_null() { String::new() } else { String::from_utf16_lossy(s.as_wide()) }
}

/// SAFETY: `a` is an address the system filled in.
unsafe fn ipv4(a: &SOCKET_ADDRESS) -> Option<Ipv4Addr> {
    let address = a.lpSockaddr.as_ref()?;
    (address.sa_family == AF_INET).then(|| Ipv4Addr::from(u32::from_be((*a.lpSockaddr.cast::<SOCKADDR_IN>()).sin_addr.S_un.S_addr)))
}

/// COM on this thread, as long as this value lives.
struct Com {
    ours: bool,
}

impl Com {
    fn start() -> Com {
        // An error is no obstacle on the window's thread, where COM runs in another mode (RPC_E_CHANGED_MODE); elsewhere the calls that
        // need COM fail. Only a success has to be taken back.
        Com { ours: unsafe { CoInitializeEx(None, COINIT_MULTITHREADED) }.is_ok() }
    }
}

impl Drop for Com {
    fn drop(&mut self) {
        if self.ours {
            unsafe { CoUninitialize() }
        }
    }
}

/// The connected networks: the id of the adapter, and whether Windows treats the network as Public.
fn networks() -> Result<Vec<(String, bool)>> {
    let _com = Com::start(); // dropped last, after every object made below
    let mut out = Vec::new();
    // SAFETY: plain COM calls; the crate gives every object back
    unsafe {
        let manager: INetworkListManager = CoCreateInstance(&NetworkListManager, None, CLSCTX_ALL)?;
        let connections = manager.GetNetworkConnections()?;
        loop {
            let (mut one, mut count) = ([None], 0);
            connections.Next(&mut one, Some(&mut count))?;
            let [Some(connection)] = one else { return Ok(out) };
            out.extend(network(&connection)); // one that went away meanwhile is left out
        }
    }
}

unsafe fn network(connection: &INetworkConnection) -> Result<(String, bool)> {
    let public = connection.GetNetwork()?.GetCategory()? == NLM_NETWORK_CATEGORY_PUBLIC;
    Ok((guid_text(connection.GetAdapterId()?.to_u128()), public))
}

fn memory_status() -> Option<MEMORYSTATUSEX> {
    let mut status = MEMORYSTATUSEX { dwLength: std::mem::size_of::<MEMORYSTATUSEX>() as u32, ..Default::default() };
    unsafe { GlobalMemoryStatusEx(&mut status) }.ok()?;
    Some(status)
}

pub fn memory() -> Option<Memory> {
    // programs also end when the page file cannot grow, with memory still free
    memory_status().map(|s| Memory { total: s.ullTotalPhys, free: s.ullAvailPhys.min(s.ullAvailPageFile) })
}

pub fn memory_with_reserved() -> Option<Memory> {
    memory_status().map(|s| Memory { total: s.ullTotalPhys, free: s.ullAvailPhys })
}

pub fn free_space(dir: &Path) -> Option<u64> {
    // the empty part gives the path the backslash at its end that a network share needs
    let folder = HSTRING::from(super::existing_folder(dir)?.join("").as_path());
    let mut free = 0;
    unsafe { GetDiskFreeSpaceExW(&folder, Some(&mut free), None, None) }.ok()?;
    Some(free)
}

pub fn processor() -> Processor {
    let brand = processor_value(w!("ProcessorNameString")).map(|bytes| {
        let units: Vec<u16> = bytes.chunks_exact(2).map(|b| u16::from_le_bytes([b[0], b[1]])).take_while(|&u| u != 0).collect();
        String::from_utf16_lossy(&units)
    });
    Processor { brand, microcode: processor_value(w!("Update Revision")).and_then(|bytes| microcode_revision(&bytes)) }
}

/// A registry value of the first processor.
fn processor_value(name: PCWSTR) -> Option<Vec<u8>> {
    let mut value = vec![0u8; 512];
    let mut len = value.len() as u32;
    // SAFETY: the names are NUL-terminated and len says how much value holds
    let rc = unsafe {
        RegGetValueW(HKEY_LOCAL_MACHINE, w!(r"HARDWARE\DESCRIPTION\System\CentralProcessor\0"), name, RRF_RT_ANY, None, Some(value.as_mut_ptr().cast()), Some(&mut len))
    };
    value.truncate(len as usize);
    (rc == ERROR_SUCCESS).then_some(value)
}

/// A handle that is closed when it goes.
struct Handle(HANDLE);

impl Drop for Handle {
    fn drop(&mut self) {
        let _ = unsafe { CloseHandle(self.0) }; // nothing to be done about a failure
    }
}

pub fn program_running(name: &str) -> bool {
    let Ok(processes) = (unsafe { CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0) }).map(Handle) else { return false };
    let mut entry = PROCESSENTRY32W { dwSize: std::mem::size_of::<PROCESSENTRY32W>() as u32, ..Default::default() };
    let mut more = unsafe { Process32FirstW(processes.0, &mut entry) };
    while more.is_ok() {
        let len = entry.szExeFile.iter().position(|&u| u == 0).unwrap_or(entry.szExeFile.len());
        if same_file_name(&String::from_utf16_lossy(&entry.szExeFile[..len]), name) {
            return true;
        }
        more = unsafe { Process32NextW(processes.0, &mut entry) };
    }
    false
}

/// From the system folder only: a file of that name in the launcher's folder or the current one must not run.
pub fn vulkan_loader() -> std::result::Result<VulkanLoader, String> {
    // SAFETY: the names are NUL-terminated, and the entry point has the type the Vulkan specification gives it
    unsafe {
        let loader = LoadLibraryExW(w!("vulkan-1.dll"), None, LOAD_LIBRARY_SEARCH_SYSTEM32).map_err(|e| e.message())?;
        let entry = GetProcAddress(loader, s!("vkGetInstanceProcAddr")).ok_or(NO_ENTRY_POINT)?;
        Ok(VulkanLoader { get_instance_proc_addr: std::mem::transmute::<unsafe extern "system" fn() -> isize, GetInstanceProcAddr>(entry) })
    }
}
