// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The graphics devices Vulkan finds on this PC. It loads the driver: a second or a few.

use crate::platform::this_pc::{self, GetInstanceProcAddr};

pub struct Gpu {
    pub name: String,
    /// (major, minor)
    pub api: (u32, u32),
    /// A renderer in software, no card.
    pub software: bool,
    /// Part of the processor, not a card of its own.
    pub built_in: bool,
}

pub enum Vulkan {
    NoLoader(String),
    Failed(String),
    Gpus(Vec<Gpu>),
}

pub fn probe() -> Vulkan {
    match this_pc::vulkan_loader() {
        // SAFETY: the entry point is the loader's own
        Ok(loader) => unsafe { list_gpus(loader.get_instance_proc_addr) },
        Err(why) => Vulkan::NoLoader(why),
    }
}

/// Every graphics device of this PC is part of its processor.
pub fn only_built_in() -> bool {
    let Vulkan::Gpus(gpus) = probe() else { return false };
    let mut hardware = gpus.iter().filter(|g| !g.software).peekable();
    hardware.peek().is_some() && hardware.all(|g| g.built_in)
}

/// Reads one Vulkan device's `VkPhysicalDeviceProperties` (apiVersion at 0, deviceType at 16, deviceName at 20, 256 bytes).
fn parse_gpu(props: &[u8]) -> Option<Gpu> {
    if props.len() < 276 {
        return None;
    }
    let u = |o: usize| u32::from_le_bytes([props[o], props[o + 1], props[o + 2], props[o + 3]]);
    let api = u(0);
    let name_bytes = &props[20..276];
    let end = name_bytes.iter().position(|&b| b == 0).unwrap_or(name_bytes.len());
    Some(Gpu {
        name: String::from_utf8_lossy(&name_bytes[..end]).trim().to_string(),
        api: ((api >> 22) & 0x7F, (api >> 12) & 0x3FF),
        software: u(16) == 4, // VK_PHYSICAL_DEVICE_TYPE_CPU
        built_in: u(16) == 1, // VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU
    })
}

/// Makes an instance through the loader's vkGetInstanceProcAddr and lists its devices. The loader runs the driver in this
/// process.
unsafe fn list_gpus(gpa: GetInstanceProcAddr) -> Vulkan {
    use std::ffi::c_void;
    #[repr(C)]
    struct InstanceInfo {
        s_type: u32,
        next: *const c_void,
        flags: u32,
        app: *const c_void,
        layers: u32,
        layer_names: *const *const u8,
        exts: u32,
        ext_names: *const *const u8,
    }
    type Create = unsafe extern "system" fn(*const InstanceInfo, *const c_void, *mut *mut c_void) -> i32;
    type Enum = unsafe extern "system" fn(*mut c_void, *mut u32, *mut *mut c_void) -> i32;
    type Props = unsafe extern "system" fn(*mut c_void, *mut u64);
    type Destroy = unsafe extern "system" fn(*mut c_void, *const c_void);

    let create = gpa(std::ptr::null_mut(), c"vkCreateInstance".as_ptr().cast());
    if create.is_null() {
        return Vulkan::Failed("the Vulkan loader has no vkCreateInstance".into());
    }
    let create: Create = std::mem::transmute(create);
    let info = InstanceInfo { s_type: 1, next: std::ptr::null(), flags: 0, app: std::ptr::null(), layers: 0, layer_names: std::ptr::null(), exts: 0, ext_names: std::ptr::null() };
    let mut inst: *mut c_void = std::ptr::null_mut();
    let rc = create(&info, std::ptr::null(), &mut inst);
    if rc != 0 || inst.is_null() {
        return Vulkan::Failed(format!("vkCreateInstance failed (VkResult {}): no working Vulkan driver", rc));
    }
    let enumerate = gpa(inst, c"vkEnumeratePhysicalDevices".as_ptr().cast());
    let props = gpa(inst, c"vkGetPhysicalDeviceProperties".as_ptr().cast());
    let destroy = gpa(inst, c"vkDestroyInstance".as_ptr().cast());
    let mut gpus = Vec::new();
    if !enumerate.is_null() && !props.is_null() {
        let enumerate: Enum = std::mem::transmute(enumerate);
        let props: Props = std::mem::transmute(props);
        let mut n = 0u32;
        if enumerate(inst, &mut n, std::ptr::null_mut()) == 0 && n > 0 {
            let mut devs = vec![std::ptr::null_mut::<c_void>(); n as usize];
            if enumerate(inst, &mut n, devs.as_mut_ptr()) >= 0 {
                for d in devs.iter().take(n as usize) {
                    // VkPhysicalDeviceProperties is 824 bytes
                    let mut buf = [0u64; 128];
                    props(*d, buf.as_mut_ptr());
                    let bytes: Vec<u8> = buf.iter().flat_map(|x| x.to_le_bytes()).collect();
                    if let Some(g) = parse_gpu(&bytes) {
                        gpus.push(g);
                    }
                }
            }
        }
    }
    if !destroy.is_null() {
        let destroy: Destroy = std::mem::transmute(destroy);
        destroy(inst, std::ptr::null());
    }
    if gpus.is_empty() {
        Vulkan::Failed("The Vulkan loader found no graphics device".into())
    } else {
        Vulkan::Gpus(gpus)
    }
}
