// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors

use super::Priority;
use std::os::windows::ffi::OsStrExt;
use std::os::windows::io::AsRawHandle;
use std::os::windows::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::{Child, Command};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::OnceLock;
use std::time::{Duration, Instant};
use windows::core::{w, Interface, PCWSTR};
use windows::Win32::Foundation::{CloseHandle, ERROR_SUCCESS, HANDLE, POINT};
use windows::Win32::System::Com::{CoCreateInstance, CoInitializeEx, CoUninitialize, IPersistFile, CLSCTX_INPROC_SERVER, COINIT_APARTMENTTHREADED};
use windows::Win32::UI::Shell::{IShellLinkW, ShellLink};
use windows::Win32::Globalization::GetUserDefaultLocaleName;
use windows::Win32::System::Console::{AttachConsole, SetConsoleCtrlHandler, ATTACH_PARENT_PROCESS};
use windows::Win32::System::JobObjects::{
    AssignProcessToJobObject, CreateJobObjectW, JobObjectBasicAccountingInformation, JobObjectExtendedLimitInformation, QueryInformationJobObject,
    SetInformationJobObject, TerminateJobObject, JOBOBJECT_BASIC_ACCOUNTING_INFORMATION, JOBOBJECT_EXTENDED_LIMIT_INFORMATION, JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE,
};
use windows::Win32::UI::WindowsAndMessaging::{GetCursorPos, SetCursorPos};
use windows::Win32::System::Registry::{RegGetValueW, HKEY_CURRENT_USER, RRF_RT_REG_SZ};
use windows::Win32::System::Threading::{BELOW_NORMAL_PRIORITY_CLASS, CREATE_NO_WINDOW, IDLE_PRIORITY_CLASS, NORMAL_PRIORITY_CLASS};

pub const OS_NAME: &str = "Windows";
pub const GAME_EXE: &str = "pkp.exe";
pub const RUNTIME_LIB: &str = "pkp_rt.dll";
pub const LINK_LIB: &str = "pkp_rt.lib";
pub const PYTHON: &str = "python/python.exe";
pub const ZIG: Option<&str> = Some("build/zig/zig.exe");
/// The shader translator of the package, and what the translator calls this system.
pub const HARNESS: &str = "harness/spirv_harness.exe";
pub const HARNESS_HOST: &str = "desktop";
pub const OPENER: &str = "explorer.exe";

pub fn tools_dir(program_dir: &Path) -> PathBuf {
    program_dir.join("tools")
}

pub fn beside_game(program_dir: &Path) -> Vec<(PathBuf, &'static str)> {
    let decoders = ["astcdec-avx2-shared.dll", "astcdec-sse4.1-shared.dll", "astcdec-sse2-shared.dll"];
    let names = [RUNTIME_LIB, "libusb-1.0.dll", "assets", "fonts", "upscalers"].into_iter().chain(decoders);
    names.map(|name| (program_dir.join(name), name)).collect()
}

pub fn default_game_dir(program_dir: &Path) -> PathBuf {
    program_dir.to_path_buf()
}

/// Only a Mac has iCloud Drive as a part of the system.
pub fn icloud_folders() -> Vec<PathBuf> {
    Vec::new()
}

pub fn game_mode() -> bool {
    false
}

pub fn system_language() -> Option<String> {
    let mut name = [0u16; 85]; // LOCALE_NAME_MAX_LENGTH
    // SAFETY: the crate passes the length along
    let len = unsafe { GetUserDefaultLocaleName(&mut name) };
    let len = usize::try_from(len).ok()?.checked_sub(1)?; // it counts the 0 at the end
    Some(String::from_utf16_lossy(&name[..len])).filter(|n| !n.is_empty())
}

/// The program has no console of its own. An error means that it was not started from one.
pub fn attach_console() {
    let _ = unsafe { AttachConsole(ATTACH_PARENT_PROCESS) };
}

pub fn wake_pointer() {
    let mut at = POINT::default();
    // SAFETY: plain system calls; `at` is a valid out pointer
    unsafe {
        if GetCursorPos(&mut at).is_err() {
            return;
        }
        // at the right edge of the screens the pointer cannot go further right
        let _ = SetCursorPos(at.x + 1, at.y);
        let mut now = at;
        if GetCursorPos(&mut now).is_ok() && now == at {
            let _ = SetCursorPos(at.x - 1, at.y);
        }
    }
}

pub fn catch_interrupt(flag: &'static AtomicBool) {
    static FLAG: OnceLock<&AtomicBool> = OnceLock::new();
    unsafe extern "system" fn on_event(_: u32) -> windows::core::BOOL {
        if let Some(flag) = FLAG.get() {
            flag.store(true, Ordering::SeqCst);
        }
        true.into()
    }
    let _ = FLAG.set(flag);
    // SAFETY: the handler stays for the life of the program
    let _ = unsafe { SetConsoleCtrlHandler(Some(on_event), true) };
}

/// How long the programs of a job may take to be gone.
const PATIENCE: Duration = Duration::from_secs(3);

/// A job object: all a tool starts belongs to it, and Windows ends them when the last handle closes, also after a crash. None: Windows
/// gave none, and only the tool itself is ended.
pub struct Group(Option<HANDLE>);

// SAFETY: a job's handle may be used from any thread
unsafe impl Send for Group {}

impl Group {
    fn new() -> Group {
        // SAFETY: plain system calls; the handle is ours until it goes
        unsafe {
            let Ok(job) = CreateJobObjectW(None, None) else { return Group(None) };
            let group = Group(Some(job));
            let mut limits = JOBOBJECT_EXTENDED_LIMIT_INFORMATION::default();
            limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            let size = std::mem::size_of_val(&limits) as u32;
            match SetInformationJobObject(job, JobObjectExtendedLimitInformation, std::ptr::from_ref(&limits).cast(), size) {
                Ok(()) => group,
                Err(_) => Group(None),
            }
        }
    }

    pub fn stop(&self, child: &mut Child) {
        self.stop_rest(child);
        let _ = child.kill();
    }

    /// Returns when all of the job have ended: their memory is free only then.
    pub fn stop_rest(&self, _child: &Child) {
        let Some(job) = self.0 else { return };
        let _ = unsafe { TerminateJobObject(job, 1) };
        let asked = Instant::now();
        while asked.elapsed() < PATIENCE && running(job) > 0 {
            std::thread::sleep(Duration::from_millis(20));
        }
    }
}

/// How many programs of a job are left; 0 also when Windows does not say.
fn running(job: HANDLE) -> u32 {
    let mut counts = JOBOBJECT_BASIC_ACCOUNTING_INFORMATION::default();
    let size = std::mem::size_of_val(&counts) as u32;
    // SAFETY: size is that of the structure this question fills
    let asked = unsafe { QueryInformationJobObject(Some(job), JobObjectBasicAccountingInformation, std::ptr::from_mut(&mut counts).cast(), size, None) };
    asked.map_or(0, |()| counts.ActiveProcesses)
}

impl Drop for Group {
    fn drop(&mut self) {
        if let Some(job) = self.0 {
            let _ = unsafe { CloseHandle(job) };
        }
    }
}

pub fn spawn(command: &mut Command, priority: Priority) -> std::io::Result<(Child, Group)> {
    let class = match priority {
        Priority::Normal => NORMAL_PRIORITY_CLASS,
        Priority::Low => BELOW_NORMAL_PRIORITY_CLASS,
        Priority::Idle => IDLE_PRIORITY_CLASS,
    };
    let group = Group::new();
    let child = command.creation_flags((CREATE_NO_WINDOW | class).0).spawn()?;
    if let Some(job) = group.0 {
        // what the tool starts in the moment before this line stays outside; the tools take far longer for that
        let _ = unsafe { AssignProcessToJobObject(job, HANDLE(child.as_raw_handle())) };
    }
    Ok((child, group))
}

/// Windows ends no program when memory runs out: the program's own request fails.
pub fn killed(_status: std::process::ExitStatus) -> bool {
    false
}

pub const STEAM_PROCESSES: [&str; 1] = ["steam.exe"];
pub const CAN_REPLACE_ITSELF: bool = true;

pub fn package_suffix() -> String {
    "-windows-x64.zip".into()
}

pub fn pc_name() -> Option<String> {
    std::env::var("COMPUTERNAME").ok().filter(|n| !n.is_empty())
}

/// The system's own, which reads zip; never one found on PATH.
pub fn tar() -> Command {
    let root = std::env::var_os("SystemRoot").unwrap_or_else(|| "C:\\Windows".into());
    Command::new(PathBuf::from(root).join("System32").join("tar.exe"))
}

pub fn steam_roots(_home: &Path) -> Vec<PathBuf> {
    let usual = ["ProgramFiles(x86)", "ProgramFiles"].into_iter().filter_map(std::env::var_os).map(|p| PathBuf::from(p).join("Steam"));
    let mut roots: Vec<PathBuf> = steam_says().into_iter().collect();
    for folder in usual {
        if !roots.iter().any(|r| r.as_os_str().eq_ignore_ascii_case(&folder)) {
            roots.push(folder);
        }
    }
    roots
}

/// Where Steam says it is; it can be installed on any drive.
fn steam_says() -> Option<PathBuf> {
    let mut text = [0u16; 1024];
    let mut bytes = std::mem::size_of_val(&text) as u32;
    // SAFETY: the names end with 0, and bytes says how much text holds
    let rc = unsafe { RegGetValueW(HKEY_CURRENT_USER, w!(r"Software\Valve\Steam"), w!("SteamPath"), RRF_RT_REG_SZ, None, Some(text.as_mut_ptr().cast()), Some(&mut bytes)) };
    let len = text.iter().position(|&c| c == 0)?;
    // it writes its own path with forward slashes
    (rc == ERROR_SUCCESS && len > 0).then(|| PathBuf::from(String::from_utf16_lossy(&text[..len]).replace('/', "\\")))
}

/// In the Start menu of this player.
pub fn menu_entry_path() -> Option<PathBuf> {
    Some(dirs::data_dir()?.join("Microsoft\\Windows\\Start Menu\\Programs\\PKPal.lnk"))
}

/// The icon is the program's own.
pub fn write_menu_entry(file: &Path, program: &Path, _icon: &Path) -> std::io::Result<()> {
    let wide = |p: &Path| p.as_os_str().encode_wide().chain(Some(0)).collect::<Vec<u16>>();
    let (file, folder, program) = (wide(file), wide(program.parent().unwrap_or(Path::new(""))), wide(program));
    // on a thread of its own, so that the window's use of COM is not changed
    std::thread::spawn(move || -> windows::core::Result<()> {
        // SAFETY: the texts end with 0 and live as long as the calls; the objects go before CoUninitialize
        unsafe {
            CoInitializeEx(None, COINIT_APARTMENTTHREADED).ok()?;
            let made = (|| {
                let link: IShellLinkW = CoCreateInstance(&ShellLink, None, CLSCTX_INPROC_SERVER)?;
                link.SetPath(PCWSTR(program.as_ptr()))?;
                link.SetWorkingDirectory(PCWSTR(folder.as_ptr()))?;
                link.cast::<IPersistFile>()?.Save(PCWSTR(file.as_ptr()), true)
            })();
            CoUninitialize();
            made
        }
    })
    .join()
    .map_err(|_| std::io::Error::other("the shortcut's thread ended"))?
    .map_err(std::io::Error::other)
}
