// SPDX-License-Identifier: GPL-3.0-only
// Compiled inside the pinned checkout's parent. Keep WSM's original module files intact.
#![allow(dead_code)]
extern crate self as wsm_dynarmic_sys;
#[path = "wsm/crates/wsm-dynarmic-sys/src/lib.rs"]
mod ffi;
pub use ffi::*;
#[path = "wsm/src/vm.rs"]
mod vm;
#[path = "wsm/src/commpage.rs"]
mod commpage;
#[path = "wsm/src/dynarmic.rs"]
mod dynarmic;

use commpage::HostClock;
use dynarmic::{DynarmicCpu, StepExit, ThreadContext};
use vm::{MappedFile, VmSpace, GUEST_PAGE_SIZE, PROT_WRITE};
#[cfg(test)]
use vm::{PROT_EXEC, PROT_READ};

struct Guest {
    cpu: DynarmicCpu,
    vm: VmSpace,
    clock: HostClock,
    regs: ThreadContext,
    saved: Vec<ThreadContext>,
    image: Option<std::sync::Arc<MappedFile>>,
}

impl Guest {
    fn new() -> Result<Self, String> {
        let mut vm = VmSpace::new();
        let clock = HostClock::new();
        let cpu = DynarmicCpu::new(&mut vm, &clock, 0)?;
        Ok(Self { cpu, vm, clock, regs: ThreadContext::default(), saved: Vec::new(), image: None })
    }
    fn run(&mut self) -> StepExit {
        self.cpu.run_until_event(&mut self.vm, &self.clock, &mut self.regs)
    }
}

// Private ABI used only by probe.cpp. The driver owns one handle per guest,
// uses it on one thread and never re-enters the bridge during execution.
#[unsafe(no_mangle)]
extern "C" fn probe_create() -> *mut Guest {
    Guest::new().map(|g| Box::into_raw(Box::new(g))).unwrap_or(std::ptr::null_mut())
}

#[unsafe(no_mangle)]
unsafe extern "C" fn probe_destroy(guest: *mut Guest) {
    drop(unsafe { Box::from_raw(guest) });
}

#[unsafe(no_mangle)]
unsafe extern "C" fn probe_open(g: &mut Guest, name: *const u16, units: usize, size: &mut usize) -> *const u8 {
    use std::os::windows::ffi::OsStringExt;
    let path = std::ffi::OsString::from_wide(unsafe { std::slice::from_raw_parts(name, units) });
    let Ok(file) = MappedFile::open_readonly(path) else { return std::ptr::null() };
    *size = file.len();
    let bytes = file.as_slice().as_ptr();
    g.image = Some(file);
    bytes
}

#[unsafe(no_mangle)]
unsafe extern "C" fn probe_map(g: &mut Guest, addr: u64, len: u64, prot: u32, p: *const u8, n: usize) -> bool {
    if n as u64 > len { return false; }
    let data = if n == 0 { &[] } else { unsafe { std::slice::from_raw_parts(p, n) } };
    // Process::load supplies a subslice of the mapped Mach-O for each segment.
    // Never map file bytes beyond filesize into the zero-filled tail.
    if let Some(file) = &g.image {
        let offset = (p as usize).wrapping_sub(file.as_slice().as_ptr() as usize);
        let full = n as u64 / GUEST_PAGE_SIZE * GUEST_PAGE_SIZE;
        if full != 0 && offset <= file.len() && n <= file.len() - offset {
            if g.vm.map_file_fixed(addr, full, file.clone(), offset as u64, prot, prot, prot & PROT_WRITE != 0).is_err() {
                return false;
            }
            return full == len || g.vm.map_bytes_fixed(addr + full, len - full, &data[full as usize..],
                                                        prot, prot, false).is_ok();
        }
    }
    g.vm.map_bytes_fixed(addr, len, data, prot, prot, false).is_ok()
}

#[unsafe(no_mangle)]
extern "C" fn probe_unmap(g: &mut Guest, addr: u64, len: u64) {
    g.vm.unmap(addr, len);
}

#[unsafe(no_mangle)]
extern "C" fn probe_protect(g: &mut Guest, addr: u64, len: u64, prot: u32) -> bool {
    g.vm.protect(addr, len, prot).is_ok()
}

#[unsafe(no_mangle)]
unsafe extern "C" fn probe_read(g: &Guest, addr: u64, p: *mut u8, n: usize) -> bool {
    n == 0 || g.vm.read_bytes(addr, unsafe { std::slice::from_raw_parts_mut(p, n) })
}

#[unsafe(no_mangle)]
unsafe extern "C" fn probe_write(g: &mut Guest, addr: u64, p: *const u8, n: usize) -> bool {
    n == 0 || g.vm.guest_write_bytes(addr, unsafe { std::slice::from_raw_parts(p, n) })
}

#[unsafe(no_mangle)]
extern "C" fn probe_start(g: &mut Guest, pc: u64, sp: u64, lr: u64, argc: u64, argv: u64, envp: u64, apple: u64) {
    g.regs.pc = pc;
    g.regs.sp = sp;
    g.regs.x[30] = lr;
    g.regs.x[..4].copy_from_slice(&[argc, argv, envp, apple]);
}

#[unsafe(no_mangle)]
extern "C" fn probe_resume(g: &mut Guest, stop: u64, x: &mut [u64; 31]) -> i32 {
    let event = g.run();
    *x = g.regs.x;
    match event {
        StepExit::Svc(0x80) => 1,
        StepExit::Svc(0) if g.regs.pc == stop + 4 => 0,
        _ => {
            eprintln!("WSM stopped at {:#x} with {event:?}", g.regs.pc);
            -1
        }
    }
}

#[unsafe(no_mangle)]
extern "C" fn probe_tls(g: &mut Guest, value: u64) {
    g.regs.tpidrro_el0 = value;
}

#[unsafe(no_mangle)]
extern "C" fn probe_switch(g: &mut Guest, previous: usize, next: usize) {
    g.saved.resize_with(g.saved.len().max(1 + previous.max(next)), ThreadContext::default);
    g.saved[previous] = std::mem::take(&mut g.regs);
    g.regs = std::mem::take(&mut g.saved[next]);
}

#[unsafe(no_mangle)]
extern "C" fn probe_worker(g: &mut Guest, pc: u64, sp: u64, args: &[u64; 8]) {
    let tls = g.regs.tpidrro_el0;
    g.regs = ThreadContext { pc, sp, tpidrro_el0: tls, ..Default::default() };
    g.regs.x[..args.len()].copy_from_slice(args);
}

#[unsafe(no_mangle)]
extern "C" fn probe_result(g: &mut Guest, value: u64, error: bool) {
    g.regs.x[0] = value;
    g.regs.nzcv = (g.regs.nzcv & !(1 << 29)) | ((error as u32) << 29);
}

#[test]
fn windows_cas_fallback_preserves_operand_width() {
    let mut g = Guest::new().unwrap();
    let code = 0x1_0000_0000;
    let addr = code + GUEST_PAGE_SIZE;
    let rw = PROT_READ | PROT_WRITE;
    let rx = PROT_READ | PROT_EXEC;
    // casal x1,x2,[x0]; svc #0x80
    let bytes: Vec<u8> = [0xc8e1fc02u32, 0xd4001001].into_iter().flat_map(u32::to_le_bytes).collect();
    g.vm.map_bytes_fixed(code, GUEST_PAGE_SIZE, &bytes, rx, rx, false).unwrap();
    g.vm.map_anon_fixed(addr, GUEST_PAGE_SIZE, rw, rw).unwrap();
    let old = 0x123456789abcdef0;
    let new = !old;
    assert!(g.vm.write_u64(addr, old));
    for expected in [old ^ (1 << 42), old] {
        g.regs.pc = code;
        g.regs.x[..3].copy_from_slice(&[addr, expected, new]);
        assert_eq!(g.run(), StepExit::Svc(0x80));
        assert_eq!(g.regs.x[1], old);
        assert_eq!(g.vm.read_u64(addr), Some(if expected == old { new } else { old }));
    }
}

#[test]
fn guest_store_splits_only_the_written_file_view() {
    let mut g = Guest::new().unwrap();
    let path = std::env::current_exe().unwrap();
    let file = MappedFile::open_readonly(&path).unwrap();
    let original = file.as_slice()[..GUEST_PAGE_SIZE as usize].to_vec();
    let code = 0x1_0000_0000;
    let a = code + GUEST_PAGE_SIZE;
    let b = a + GUEST_PAGE_SIZE;
    let rw = PROT_READ | PROT_WRITE;
    for base in [a, b] {
        g.vm.map_file_fixed(base, GUEST_PAGE_SIZE, file.clone(), 0, rw, rw, true).unwrap();
    }
    // str x1,[x0]; ldr x2,[x0]; ldr x3,[x4]; svc #0x80
    let bytes: Vec<u8> = [0xf9000001u32, 0xf9400002, 0xf9400083, 0xd4001001]
        .into_iter().flat_map(u32::to_le_bytes).collect();
    let rx = PROT_READ | PROT_EXEC;
    g.vm.map_bytes_fixed(code, GUEST_PAGE_SIZE, &bytes, rx, rx, false).unwrap();
    for offset in [0, 4096, 8192, GUEST_PAGE_SIZE - 8] {
        let before = u64::from_le_bytes(original[offset as usize..][..8].try_into().unwrap());
        g.regs.pc = code;
        g.regs.x[0] = a + offset;
        g.regs.x[1] = !before;
        g.regs.x[4] = b + offset;
        assert_eq!(g.run(), StepExit::Svc(0x80));
        assert_eq!(g.regs.x[2], !before);
        assert_eq!(g.regs.x[3], before);
        assert_eq!(g.vm.read_u64(a + offset), Some(!before));
    }
    assert_eq!(&file.as_slice()[..original.len()], original.as_slice());
    g.vm.protect(a, GUEST_PAGE_SIZE, PROT_READ).unwrap();
    g.regs.pc = code;
    assert!(matches!(g.run(), StepExit::MemFault { pc, fault } if pc == code && fault.is_write));
}
