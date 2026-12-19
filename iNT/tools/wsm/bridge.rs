// SPDX-License-Identifier: GPL-3.0-only
// Compiled inside the pinned checkout's parent. Keep WSM's original module files intact.
#![allow(dead_code)]
extern crate self as wsm_dynarmic_sys;
#[path = "wsm/crates/wsm-dynarmic-sys/src/lib.rs"]
mod ffi;
pub use ffi::*;
#[path = "pages.rs"]
mod vm;
#[path = "wsm/src/commpage.rs"]
mod commpage;
#[path = "cpu.rs"]
mod dynarmic;

use commpage::HostClock;
use dynarmic::{DynarmicCpu, StepExit, ThreadContext};
use vm::{MappedFile, VmSpace, GUEST_PAGE_SIZE, PROT_WRITE};
#[cfg(test)]
use vm::{PROT_EXEC, PROT_READ};

fn casp(word: u32) -> bool {
    word & 0xffa0_7c00 == 0x4820_7c00
}

// Dynarmic treats PAC HINT aliases as NOPs and requires fastmem for CASP.
// Break only in the translation stream. Guest code loads see the original.
fn decode_instruction(word: u32) -> u32 {
    if casp(word) || (word & 0xffff_f01f == 0xd503_201f && matches!((word >> 5) & 127, 7|8|10|12|14|24..=31)) {
        0xd420_0000
    } else { word }
}

fn data_address(addr: u64) -> u64 {
    if addr & (1 << 55) == 0 { addr & 0x00ff_ffff_ffff_ffff } else { addr }
}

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
        let event = self.cpu.run_until_event(&mut self.vm, &self.clock, &mut self.regs);
        if let StepExit::UndefinedInsn {pc, ..} = event {
            if let Some(word) = self.vm.fetch_code_u32(pc).filter(|&w| casp(w)) {
                return self.compare_pair(pc, word).unwrap_or(event);
            }
        }
        event
    }

    // This Dynarmic revision requires fastmem for 128-bit CASP. Serialize
    // both halves on the single guest CPU, before it can yield to a worker.
    fn compare_pair(&mut self, pc: u64, word: u32) -> Option<StepExit> {
        let rs = ((word >> 16) & 31) as usize;
        let rn = ((word >> 5) & 31) as usize;
        let rt = (word & 31) as usize;
        let addr = if rn == 31 { self.regs.sp } else { self.regs.x[rn] };
        if (rs | rt) & 1 != 0 || addr & 15 != 0 { return None; }
        let pair = |r| {
            let lo = self.regs.x[r] as u128;
            let hi = if r == 30 { 0 } else { self.regs.x[r+1] as u128 };
            (lo | hi << 64).to_le_bytes()
        };
        let mut old = [0; 16];
        if !self.vm.guest_read_bytes(addr, &mut old) ||
            !self.vm.guest_write_bytes(addr, &if old == pair(rs) { pair(rt) } else { old }) {
            self.regs.pc = pc;
            return Some(StepExit::MemFault {pc, fault: self.vm.last_fault.take()?});
        }
        let old = u128::from_le_bytes(old);
        self.regs.x[rs] = old as u64;
        if rs != 30 { self.regs.x[rs+1] = (old >> 64) as u64; }
        self.regs.pc = pc + 4;
        self.cpu.clear_monitor();
        Some(StepExit::Halted {reason: 0})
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
unsafe extern "C" fn probe_shared(g: &mut Guest, addr: u64, len: u64, prot: u32, view: *mut u8) -> bool {
    unsafe { g.vm.map_host_view(addr, len, prot, view) }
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
    // Kernel copyout, loader fixups and commpage setup. Process checks
    // permissions before copyout. JIT stores still use guest_write_bytes.
    n == 0 || g.vm.write_bytes_force(addr, unsafe { std::slice::from_raw_parts(p, n) })
}

#[unsafe(no_mangle)]
extern "C" fn probe_start(g: &mut Guest, pc: u64, sp: u64, lr: u64, argc: u64, argv: u64, envp: u64, apple: u64) {
    g.regs.pc = pc;
    g.regs.sp = sp;
    g.regs.x[30] = lr;
    g.regs.x[..4].copy_from_slice(&[argc, argv, envp, apple]);
}

#[repr(C)]
struct Stop {
    pc: u64, sp: u64, x: [u64; 31], address: u64, ticks: u64,
    instruction: u32, detail: u32,
}

unsafe extern "C" {
    fn iuwp_set_ticks(budget: u64);
    fn iuwp_used_ticks() -> u64;
}

#[unsafe(no_mangle)]
extern "C" fn probe_resume(g: &mut Guest, budget: u64, stop: &mut Stop) -> i32 {
    unsafe { iuwp_set_ticks(budget) };
    let event = g.run();
    stop.x = g.regs.x;
    stop.sp = g.regs.sp;
    stop.pc = g.regs.pc;
    stop.ticks = unsafe { iuwp_used_ticks() };
    if stop.pc >> 47 != 0 {
        eprintln!("invalid guest PC {:#x}", stop.pc);
        return -1;
    }
    match event {
        StepExit::Svc(0x80) => 1,
        StepExit::Svc(_) => 5,
        StepExit::MemFault { pc, fault } => {
            g.regs.pc = pc;
            stop.pc = pc;
            stop.address = fault.addr;
            stop.detail = if fault.is_exec { 4 } else if fault.is_write { 2 } else { 1 };
            2
        }
        StepExit::UndefinedInsn {pc, code} => {
            stop.pc = pc;
            stop.detail = code;
            stop.instruction = g.vm.fetch_code_u32(pc).unwrap_or_default();
            3
        }
        StepExit::Halted { reason: 0 | HALT_CACHE_INVALIDATION } => 4,
        _ => {
            eprintln!("WSM stopped at {:#x} with {event:?}", g.regs.pc);
            -1
        }
    }
}

#[unsafe(no_mangle)]
extern "C" fn probe_continue(g: &mut Guest, stop: &Stop) {
    g.regs.pc = stop.pc;
    g.regs.sp = stop.sp;
    g.regs.x = stop.x;
}

// Transfer SIMD state only for instructions the JIT cannot translate. A
// regular PAC or SVC exit does not need a second copy of the vector file.
#[repr(C)]
struct SimdState {
    v: [[u64; 2]; 32],
    fpcr: u32, fpsr: u32, nzcv: u32,
}

#[unsafe(no_mangle)]
extern "C" fn probe_simd(g: &mut Guest, state: &mut SimdState, write: bool) {
    let r = &mut g.regs;
    if write {
        (r.v, r.fpcr, r.fpsr, r.nzcv) = (state.v, state.fpcr, state.fpsr, state.nzcv);
    } else {
        *state = SimdState { v: r.v, fpcr: r.fpcr, fpsr: r.fpsr, nzcv: r.nzcv };
    }
}

#[unsafe(no_mangle)]
extern "C" fn probe_pc(g: &mut Guest, pc: u64) -> u64 {
    if pc != 0 { g.regs.pc = pc; }
    g.regs.pc
}

#[unsafe(no_mangle)]
extern "C" fn probe_tls(g: &mut Guest, value: u64) {
    g.regs.tpidrro_el0 = value;
}

#[unsafe(no_mangle)]
extern "C" fn probe_switch(g: &mut Guest, previous: usize, next: usize) {
    if previous != next { g.cpu.clear_monitor(); }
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
fn indirect_loop_yields_without_a_syscall() {
    let mut g = Guest::new().unwrap();
    let code = 0x1_0000_0000;
    let rx = PROT_READ | PROT_EXEC;
    g.vm.map_bytes_fixed(code, GUEST_PAGE_SIZE, &0xd61f0000u32.to_le_bytes(), rx, rx, false).unwrap();
    g.regs.pc = code;
    g.regs.x[0] = code;
    for budget in [128, 1024] {
        unsafe { iuwp_set_ticks(budget) };
        assert_eq!(g.run(), StepExit::Halted { reason: 0 });
        assert_eq!(unsafe { iuwp_used_ticks() }, budget);
        assert_eq!(g.regs.pc, code);
    }
}

#[test]
fn cold_atomic_fault_restarts_at_cas_with_expected_value_intact() {
    let mut g = Guest::new().unwrap();
    let code = 0x1_0000_0000;
    let data = code + GUEST_PAGE_SIZE;
    let rw = PROT_READ | PROT_WRITE;
    let rx = PROT_READ | PROT_EXEC;
    // add x3,x3,#1; casal x1,x2,[x0]; svc #0x80
    let bytes: Vec<u8> = [0x91000463u32, 0xc8e1fc02, 0xd4001001]
        .into_iter().flat_map(u32::to_le_bytes).collect();
    g.vm.map_bytes_fixed(code, GUEST_PAGE_SIZE, &bytes, rx, rx, false).unwrap();
    g.regs.pc = code;
    g.regs.x[..3].copy_from_slice(&[data, 37, 42]);
    assert!(matches!(g.run(), StepExit::MemFault {pc, fault} if pc == code + 4 && fault.addr == data));
    assert_eq!(g.regs.x[1], 37);
    g.vm.map_anon_fixed(data, GUEST_PAGE_SIZE, rw, rw).unwrap();
    assert!(g.vm.write_u64(data, 37));
    assert_eq!(g.run(), StepExit::Svc(0x80));
    assert_eq!(g.regs.x[3], 1);
    assert_eq!(g.vm.read_u64(data), Some(42));
}

#[test]
fn pair_compare_checks_both_words_and_retains_data_tags() {
    let mut g = Guest::new().unwrap();
    let code = 0x1_0000_0000;
    let data = code + GUEST_PAGE_SIZE;
    let rw = PROT_READ | PROT_WRITE;
    let rx = PROT_READ | PROT_EXEC;
    // caspal x2,x3,x4,x5,[x0]; svc #0x80
    let bytes: Vec<u8> = [0x4862fc04u32, 0xd4001001].into_iter().flat_map(u32::to_le_bytes).collect();
    g.vm.map_bytes_fixed(code, GUEST_PAGE_SIZE, &bytes, rx, rx, false).unwrap();
    g.vm.map_anon_fixed(data, GUEST_PAGE_SIZE, rw, rw).unwrap();
    assert!(g.vm.write_u64(data, 17));
    assert!(g.vm.write_u64(data + 8, 29));
    for high in [28, 29] {
        g.regs.pc = code;
        g.regs.x[0] = data | (0xab << 56);
        g.regs.x[2..6].copy_from_slice(&[17, high, 37, 42]);
        assert_eq!(g.run(), StepExit::Halted {reason: 0});
        assert_eq!(g.run(), StepExit::Svc(0x80));
        assert_eq!(&g.regs.x[2..4], &[17, 29]);
        assert_eq!(g.vm.read_u64(data), Some(if high == 29 { 37 } else { 17 }));
        assert_eq!(g.vm.read_u64(data + 8), Some(if high == 29 { 42 } else { 29 }));
    }
}

#[test]
fn vectors_preserve_both_lanes_across_svc() {
    let mut g = Guest::new().unwrap();
    let code = 0x1_0000_0000;
    let data = code + GUEST_PAGE_SIZE;
    let rw = PROT_READ | PROT_WRITE;
    let rx = PROT_READ | PROT_EXEC;
    // ldr q0,[x0]; str q31,[x1]; svc #0x80
    let bytes: Vec<u8> = [0x3dc00000u32, 0x3d80003f, 0xd4001001]
        .into_iter().flat_map(u32::to_le_bytes).collect();
    g.vm.map_bytes_fixed(code, GUEST_PAGE_SIZE, &bytes, rx, rx, false).unwrap();
    g.vm.map_anon_fixed(data, GUEST_PAGE_SIZE, rw, rw).unwrap();
    g.regs.v = std::array::from_fn(|i| [i as u64, !(i as u64)]);
    let mut expected = g.regs.v;
    expected[0] = [130, 181];
    assert!(g.vm.write_u64(data, expected[0][0]));
    assert!(g.vm.write_u64(data + 8, expected[0][1]));
    g.regs.pc = code;
    g.regs.x[..2].copy_from_slice(&[data, data + 16]);
    assert_eq!(g.run(), StepExit::Svc(0x80));
    assert_eq!(g.regs.v, expected);
    assert_eq!(g.vm.read_u64(data + 16), Some(expected[31][0]));
    assert_eq!(g.vm.read_u64(data + 24), Some(expected[31][1]));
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
fn borrowed_views_track_permissions_and_outlive_an_alias() {
    // The host owns storage until after the last mapping is gone.
    let mut storage = vec![0u8; 2 * GUEST_PAGE_SIZE as usize];
    let ptr = storage.as_mut_ptr();
    let view = unsafe { ptr.add(ptr.align_offset(GUEST_PAGE_SIZE as usize)) };
    let mut g = Guest::new().unwrap();
    let code = 0x1_0000_0000;
    let a = code + GUEST_PAGE_SIZE;
    let b = a + GUEST_PAGE_SIZE;
    let rw = PROT_READ | PROT_WRITE;
    let rx = PROT_READ | PROT_EXEC;
    // str x1,[x0]; ldr x2,[x3]; svc #0x80
    let bytes: Vec<u8> = [0xf9000001u32, 0xf9400062, 0xd4001001]
        .into_iter().flat_map(u32::to_le_bytes).collect();
    g.vm.map_bytes_fixed(code, GUEST_PAGE_SIZE, &bytes, rx, rx, false).unwrap();
    unsafe {
        assert!(g.vm.map_host_view(a, GUEST_PAGE_SIZE, rw, view));
        assert!(g.vm.map_host_view(b, GUEST_PAGE_SIZE, PROT_READ, view));
    }
    g.regs.pc = code;
    g.regs.x[..4].copy_from_slice(&[a, 17, 0, b]);
    assert_eq!(g.run(), StepExit::Svc(0x80));
    assert_eq!(g.regs.x[2], 17);
    g.vm.protect(a, GUEST_PAGE_SIZE, PROT_READ).unwrap();
    g.regs.pc = code;
    g.regs.x[1] = 29;
    assert!(matches!(g.run(), StepExit::MemFault { pc, fault } if pc == code && fault.is_write));
    assert_eq!(g.vm.read_u64(b), Some(17));
    g.vm.protect(a, GUEST_PAGE_SIZE, rw).unwrap();
    assert_eq!(g.run(), StepExit::Svc(0x80));
    assert_eq!(g.regs.x[2], 29);
    g.vm.unmap(a, GUEST_PAGE_SIZE);
    assert_eq!(g.vm.read_u64(b), Some(29));
    assert_eq!(unsafe { view.cast::<u64>().read() }, 29);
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
