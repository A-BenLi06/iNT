//! Single-process macOS Darwin BSD / Mach / `mach_msg2` / MIG runtime (Phase 2).

use std::collections::BTreeMap;
use std::fs::{File, OpenOptions};
use std::io::{self, Read, Seek, SeekFrom, Write};

use crate::commpage::{
    COMM_PAGE_APPROX_TIME_OFF, COMM_PAGE_CPU_QUIESCENT_COUNTER_OFF, COMMPAGE_RW_BASE, HostClock,
    MACH_TIMEBASE_DENOM, MACH_TIMEBASE_NUMER,
};
use crate::dynarmic::{DynarmicCpu, StepExit, ThreadContext};
use crate::loader::{LoadedImage, load_guest_process};
use crate::vfs::{GuestDirEntry, GuestStat, GuestVfs, S_IFDIR, S_IFMT};
use crate::vm::{
    GUEST_PAGE_SIZE, MappedFile, PROT_EXEC, PROT_READ, PROT_WRITE, VmSpace, align_up_16k,
};

pub const GUEST_PID: u32 = 100;
pub const GUEST_PPID: u32 = 1;

pub const MACH_PORT_NULL: u32 = 0;
pub const MACH_PORT_TASK_SELF: u32 = 0x103;
pub const MACH_PORT_THREAD_SELF: u32 = 0x203;
pub const MACH_PORT_HOST_SELF: u32 = 0x303;
pub const MACH_PORT_CLOCK_REALTIME: u32 = 0x403;

const MACH_MSGH_BITS_COMPLEX: u32 = 0x8000_0000;
const MACH_MSG_TYPE_MOVE_SEND: u8 = 17;
const MACH_MSG_PORT_DESCRIPTOR: u8 = 0;
const MACH64_MSG_VECTOR: u64 = 0x0000_0001_0000_0000;

const DARWIN_AT_FDCWD: i32 = -2;
const MAP_FIXED: u32 = 0x0010;
const MAP_ANON: u32 = 0x1000;

const EPERM: i32 = 1;
const ENOENT: i32 = 2;
const EBADF: i32 = 9;
const ENOMEM: i32 = 12;
const EFAULT: i32 = 14;
const EEXIST: i32 = 17;
const ENOTDIR: i32 = 20;
const EISDIR: i32 = 21;
const EINVAL: i32 = 22;
const ENOTTY: i32 = 25;
const ERANGE: i32 = 34;
const ENOTSUP: i32 = 45;
const ENOATTR: i32 = 93;

#[derive(Debug)]
enum FdKind {
    Stdin,
    Stdout,
    Stderr,
    DevNull,
    DevZero,
    DevRandom,
    File {
        file: File,
        guest_path: String,
        stat: GuestStat,
    },
    Dir {
        guest_path: String,
        stat: GuestStat,
        entries: Vec<GuestDirEntry>,
        offset: usize,
    },
    Kqueue,
}

#[derive(Debug)]
struct FdEntry {
    kind: FdKind,
    flags: u32,
    cloexec: bool,
}

/// Complete single-process macOS ARM64 execution environment.
pub struct DarwinProcess {
    pub vm: VmSpace,
    pub vfs: GuestVfs,
    pub clock: HostClock,
    pub ctx: ThreadContext,
    pub loaded: LoadedImage,
    pub cwd: String,
    pub stdout_buf: Vec<u8>,
    pub stderr_buf: Vec<u8>,
    pub capture_stdio: bool,
    pub trace_syscalls: bool,
    fds: BTreeMap<i32, FdEntry>,
    next_port_name: u32,
    rng_state: u64,
    exit_code: Option<i32>,
}

impl DarwinProcess {
    pub fn spawn(
        runtime_dir: &std::path::Path,
        cwd: &str,
        guest_prog: &str,
        args: &[String],
        envp: &[String],
        capture_stdio: bool,
        trace_syscalls: bool,
    ) -> Result<Self, String> {
        let mut vm = VmSpace::new();
        let mut vfs = GuestVfs::open(runtime_dir)?;
        let clock = HostClock::new();

        let mut argv = Vec::with_capacity(1 + args.len());
        argv.push(guest_prog.to_string());
        argv.extend_from_slice(args);

        let loaded = load_guest_process(&mut vm, &mut vfs, &clock, cwd, guest_prog, &argv, envp)?;
        let mut ctx = ThreadContext::default();
        ctx.pc = loaded.entry_pc;
        ctx.sp = loaded.initial_sp;

        let mut fds = BTreeMap::new();
        fds.insert(
            0,
            FdEntry {
                kind: FdKind::Stdin,
                flags: 0,
                cloexec: false,
            },
        );
        fds.insert(
            1,
            FdEntry {
                kind: FdKind::Stdout,
                flags: 1,
                cloexec: false,
            },
        );
        fds.insert(
            2,
            FdEntry {
                kind: FdKind::Stderr,
                flags: 1,
                cloexec: false,
            },
        );

        let canonical_cwd = vfs.resolve_path("/", cwd, true).unwrap_or_else(|_| "/".to_string());

        Ok(Self {
            vm,
            vfs,
            clock,
            ctx,
            loaded,
            cwd: canonical_cwd,
            stdout_buf: Vec::new(),
            stderr_buf: Vec::new(),
            capture_stdio,
            trace_syscalls,
            fds,
            next_port_name: 0x1003,
            rng_state: 0x8812_3456_789A_BCDE,
            exit_code: None,
        })
    }

    /// Execute the loaded macOS binary on `x86sim/dynarmic` until it exits or faults.
    pub fn run(&mut self) -> Result<i32, String> {
        let mut cpu = DynarmicCpu::new(&mut self.vm, &self.clock, 0)?;
        loop {
            match cpu.run_until_event(&mut self.vm, &self.clock, &mut self.ctx) {
                StepExit::Svc(imm) => {
                    self.update_commpage_on_svc();
                    if let Some(code) = self.handle_svc(&mut cpu, imm)? {
                        self.exit_code = Some(code);
                        return Ok(code);
                    }
                }
                StepExit::MemFault { pc, fault } => {
                    let word = self.vm.read_u32(pc).unwrap_or(0);
                    let mut regs = String::new();
                    for r in 0..31 {
                        regs.push_str(&format!(" x{r}={:#x}", self.ctx.x[r]));
                    }
                    regs.push_str(&format!(
                        " sp={:#x} tpidrro={:#x}",
                        self.ctx.sp, self.ctx.tpidrro_el0
                    ));
                    let mut dump = String::new();
                    for &(label, base) in &[("x0", self.ctx.x[0] & !7), ("x21", self.ctx.x[21] & !7), ("x19", self.ctx.x[19] & !7)] {
                        if base >= 0x1_0000_0000 {
                            dump.push_str(&format!("\n  mem[{label}={base:#x}]:"));
                            for off in (0..64u64).step_by(8) {
                                if let Some(v) = self.vm.read_u64(base + off) {
                                    dump.push_str(&format!(" +{off:#x}={v:#x}"));
                                }
                            }
                        }
                    }
                    return Err(format!(
                        "guest memory fault at pc={pc:#x} (insn={word:#010x}) addr={:#x} write={} exec={}\n  regs:{regs}{dump}",
                        fault.addr, fault.is_write, fault.is_exec
                    ));
                }
                StepExit::UndefinedInsn { pc, code } => {
                    let word = self.vm.read_u32(pc).unwrap_or(0);
                    let mut regs = String::new();
                    for r in 0..8 {
                        regs.push_str(&format!(" x{r}={:#x}", self.ctx.x[r]));
                    }
                    regs.push_str(&format!(
                        " fp={:#x} lr={:#x} sp={:#x} tpidrro={:#x}",
                        self.ctx.x[29], self.ctx.x[30], self.ctx.sp, self.ctx.tpidrro_el0
                    ));
                    // Walk ARM64 frame pointer chain for diagnostic backtrace
                    let mut bt = String::new();
                    let mut fp = self.ctx.x[29];
                    for depth in 0..16 {
                        if fp < 0x1_0000_0000 || (fp & 7) != 0 {
                            break;
                        }
                        let Some(next_fp) = self.vm.read_u64(fp) else {
                            break;
                        };
                        let Some(lr) = self.vm.read_u64(fp + 8) else {
                            break;
                        };
                        bt.push_str(&format!("\n    #{depth}: lr={lr:#x} (fp={fp:#x})"));
                        if next_fp <= fp || next_fp - fp > 0x10_0000 {
                            break;
                        }
                        fp = next_fp;
                    }
                    // Check if x7 / stack holds a crash message
                    let x7_str = self
                        .vm
                        .read_cstring(self.ctx.x[7], 256)
                        .filter(|s| s.bytes().all(|b| (0x20..=0x7e).contains(&b) || b == b'\n'));
                    let extra = match x7_str {
                        Some(s) if !s.is_empty() => format!("\n  x7_str: {s:?}"),
                        _ => String::new(),
                    };
                    return Err(format!(
                        "guest exception code={code} at pc={pc:#x} insn={word:#010x}\n  regs:{regs}{extra}\n  backtrace:{bt}"
                    ));
                }
                StepExit::Halted { reason } => {
                    return Err(format!(
                        "unexpected halt reason={reason:#x} at pc={:#x}",
                        self.ctx.pc
                    ));
                }
            }
        }
    }

    fn update_commpage_on_svc(&mut self) {
        let (now_ticks, quiescent) = self.clock.tick_quiescent();
        self.vm
            .write_bytes_force(COMMPAGE_RW_BASE + COMM_PAGE_APPROX_TIME_OFF as u64, &now_ticks.to_le_bytes());
        self.vm.write_bytes_force(
            COMMPAGE_RW_BASE + COMM_PAGE_CPU_QUIESCENT_COUNTER_OFF as u64,
            &quiescent.to_le_bytes(),
        );
    }

    fn alloc_fd(&mut self, entry: FdEntry) -> i32 {
        let mut fd = 3;
        while self.fds.contains_key(&fd) {
            fd += 1;
        }
        self.fds.insert(fd, entry);
        fd
    }

    fn alloc_port(&mut self) -> u32 {
        let p = self.next_port_name;
        self.next_port_name += 0x100;
        p
    }

    fn next_rand_u64(&mut self) -> u64 {
        let mut x = self.rng_state;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        self.rng_state = x;
        x
    }

    fn set_bsd_ok(&mut self, val: u64) {
        self.ctx.x[0] = val;
        self.ctx.nzcv &= !(1u32 << 29); // clear C flag
    }

    fn set_bsd_err(&mut self, errno: i32) {
        self.ctx.x[0] = errno as u64;
        self.ctx.nzcv |= 1u32 << 29; // set C flag
    }

    fn handle_svc(&mut self, cpu: &mut DynarmicCpu, imm: u16) -> Result<Option<i32>, String> {
        // Phase 1 backward-compatible rewritten TLS SVCs
        if (0x4000..=0x401F).contains(&imm) {
            let rt = (imm - 0x4000) as usize;
            if rt < 31 {
                self.ctx.x[rt] = self.ctx.tpidrro_el0;
            }
            return Ok(None);
        }
        if (0x4020..=0x403F).contains(&imm) {
            let rt = (imm - 0x4020) as usize;
            if rt < 31 {
                self.ctx.x[rt] = self.ctx.tpidr_el0;
            }
            return Ok(None);
        }
        if (0x4040..=0x405F).contains(&imm) {
            let rt = (imm - 0x4040) as usize;
            let v = if rt < 31 { self.ctx.x[rt] } else { 0 };
            self.ctx.tpidr_el0 = v;
            cpu.set_tpidr_el0(v);
            return Ok(None);
        }

        if imm != 0x80 {
            return Err(format!("unsupported SVC immediate {imm:#x} at pc={:#x}", self.ctx.pc));
        }

        let x16 = self.ctx.x[16];
        let w16 = x16 as i32;

        // Machine-dependent fast trap (`x16 == 0x8000_0000`):
        //   x3 == 0: sys_icache_invalidate(addr, len)
        //   x3 == 1: sys_dcache_flush(addr, len)
        //   x3 == 2 / 3: thread_fast_set_cthread_self / thread_set_tsd_base(x0) -> TPIDRRO_EL0 = x0
        if x16 == 0x8000_0000 {
            let op = self.ctx.x[3];
            if self.trace_syscalls {
                eprintln!(
                    "[wsm] machdep op={op} (x0={:#x}, x1={:#x}, x2={:#x})",
                    self.ctx.x[0], self.ctx.x[1], self.ctx.x[2]
                );
            }
            match op {
                0 => {
                    let addr = self.ctx.x[0];
                    let len = self.ctx.x[1];
                    if len > 0 {
                        cpu.invalidate_cache_range(addr, len);
                    }
                    self.ctx.x[0] = 0;
                }
                1 => {
                    self.ctx.x[0] = 0;
                }
                2 | 3 => {
                    let val = self.ctx.x[0];
                    self.ctx.tpidrro_el0 = val;
                    cpu.set_tpidrro_el0(val);
                    self.ctx.x[0] = 0;
                }
                _ => {
                    let val = self.ctx.x[0];
                    self.ctx.tpidrro_el0 = val;
                    cpu.set_tpidrro_el0(val);
                    self.ctx.x[0] = 0;
                }
            }
            return Ok(None);
        }

        // Fast timebase traps: w16 == -3 (mach_absolute_time), w16 == -4 (mach_continuous_time)
        if w16 == -3 || w16 == -4 {
            self.ctx.x[0] = self.clock.now_ticks_24mhz();
            return Ok(None);
        }

        if w16 < 0 {
            self.handle_mach_trap(w16)?;
            return Ok(None);
        }

        self.handle_bsd_syscall(cpu, w16 as u32)
    }

    fn handle_mach_trap(&mut self, trap: i32) -> Result<(), String> {
        if self.trace_syscalls {
            eprintln!(
                "[wsm] mach trap {trap} (x0={:#x}, x1={:#x}, x2={:#x}, x3={:#x})",
                self.ctx.x[0], self.ctx.x[1], self.ctx.x[2], self.ctx.x[3]
            );
        }
        match trap {
            // _kernelrpc_mach_vm_allocate_trap(target, addr_inout_ptr, size, flags)
            -10 => {
                let addr_ptr = self.ctx.x[1];
                let size = self.ctx.x[2];
                let flags = self.ctx.x[3] as u32;
                let anywhere = (flags & 1) != 0;
                let req = self.vm.read_u64(addr_ptr).unwrap_or(0);
                let is_heap = ((flags >> 24) & 0xFF) != 0;
                let res = if anywhere || req == 0 {
                    self.vm.map_anon(req, size, PROT_READ | PROT_WRITE, is_heap)
                } else {
                    self.vm
                        .map_anon_fixed(req, size, PROT_READ | PROT_WRITE, PROT_READ | PROT_WRITE | PROT_EXEC)
                };
                match res {
                    Ok(addr) => {
                        self.vm.write_u64(addr_ptr, addr);
                        self.ctx.x[0] = 0;
                    }
                    Err(_) => self.ctx.x[0] = 3, // KERN_NO_SPACE
                }
            }
            // _kernelrpc_mach_vm_purgable_control_trap
            -11 => {
                self.ctx.x[0] = 0;
            }
            // _kernelrpc_mach_vm_deallocate_trap(target, addr, size)
            -12 => {
                let addr = self.ctx.x[1];
                let size = self.ctx.x[2];
                self.vm.unmap(addr, size);
                self.ctx.x[0] = 0;
            }
            // task_dyld_process_info_notify_get_trap
            -13 => {
                self.ctx.x[0] = 0;
            }
            // _kernelrpc_mach_vm_protect_trap(target, addr, size, set_maximum, new_prot)
            -14 => {
                let addr = self.ctx.x[1];
                let size = self.ctx.x[2];
                let new_prot = self.ctx.x[4] as u32;
                let _ = self.vm.protect(addr, size, new_prot);
                self.ctx.x[0] = 0;
            }
            // _kernelrpc_mach_vm_map_trap(target, addr_inout, size, mask, flags, cur_prot)
            -15 => {
                let addr_ptr = self.ctx.x[1];
                let size = self.ctx.x[2];
                let mask = self.ctx.x[3];
                let flags = self.ctx.x[4] as u32;
                let cur_prot = self.ctx.x[5] as u32;
                let prot = if cur_prot == 0 {
                    PROT_READ | PROT_WRITE
                } else {
                    cur_prot
                };
                let anywhere = (flags & 1) != 0;
                let req = self.vm.read_u64(addr_ptr).unwrap_or(0);
                let is_heap = ((flags >> 24) & 0xFF) != 0;
                let res = if anywhere || req == 0 {
                    self.vm
                        .map_anon_aligned(req, size, mask, prot, PROT_READ | PROT_WRITE | PROT_EXEC, is_heap)
                } else {
                    self.vm
                        .map_anon_fixed(req, size, prot, PROT_READ | PROT_WRITE | PROT_EXEC)
                };
                match res {
                    Ok(addr) => {
                        self.vm.write_u64(addr_ptr, addr);
                        self.ctx.x[0] = 0;
                    }
                    Err(_) => self.ctx.x[0] = 3,
                }
            }
            // _kernelrpc_mach_port_allocate_trap(target, right, name_out_ptr)
            -16 => {
                let name_ptr = self.ctx.x[2];
                let port = self.alloc_port();
                self.vm.write_u32(name_ptr, port);
                self.ctx.x[0] = 0;
            }
            // _kernelrpc_mach_port_deallocate_trap / mod_refs / move_member / insert_right / insert_member
            -18 | -19 | -20 | -21 | -22 | -40 | -41 | -42 | -77 => {
                self.ctx.x[0] = 0;
            }
            // _kernelrpc_mach_port_construct_trap(target, options, context, name_out_ptr)
            -24 => {
                let name_ptr = self.ctx.x[3];
                let port = self.alloc_port();
                self.vm.write_u32(name_ptr, port);
                self.ctx.x[0] = 0;
            }
            // _kernelrpc_mach_port_destruct_trap
            -25 => {
                self.ctx.x[0] = 0;
            }
            // mach_reply_port
            -26 => {
                self.ctx.x[0] = self.alloc_port() as u64;
            }
            // thread_self_trap
            -27 => {
                self.ctx.x[0] = MACH_PORT_THREAD_SELF as u64;
            }
            // task_self_trap
            -28 => {
                self.ctx.x[0] = MACH_PORT_TASK_SELF as u64;
            }
            // host_self_trap
            -29 => {
                self.ctx.x[0] = MACH_PORT_HOST_SELF as u64;
            }
            // mach_msg_trap (-31) / mach_msg_overwrite_trap (-32)
            -31 | -32 => {
                let msg_addr = self.ctx.x[0];
                let option = self.ctx.x[1] as u32;
                let send_size = self.ctx.x[2] as u32;
                let rcv_size = self.ctx.x[3] as u32;
                let rcv_msg = if trap == -32 && self.ctx.x[7] != 0 {
                    self.ctx.x[7]
                } else {
                    msg_addr
                };
                self.ctx.x[0] = self.dispatch_mig_rpc(msg_addr, send_size, rcv_msg, rcv_size, option as u64) as u64;
            }
            // mach_generate_activity_id(target, count, activity_id_out_ptr)
            -43 => {
                let out_ptr = self.ctx.x[2];
                let id = self.next_rand_u64() & 0x7FFF_FFFF_FFFF_FFFF;
                self.vm.write_u64(out_ptr, id);
                self.ctx.x[0] = 0;
            }
            // pid_for_task(target_tport, pid_out_ptr)
            -46 => {
                let out_ptr = self.ctx.x[1];
                self.vm.write_u32(out_ptr, GUEST_PID);
                self.ctx.x[0] = 0;
            }
            // mach_msg2_trap(data, option64, msgh_bits_and_send_size, msgh_remote_and_local_port,
            //                msgh_voucher_and_id, desc_count_and_rcv_name, rcv_size_and_priority, timeout)
            -47 => {
                let data_addr = self.ctx.x[0];
                let option64 = self.ctx.x[1];
                let send_size = (self.ctx.x[2] >> 32) as u32;
                let rcv_size = (self.ctx.x[6] & 0xFFFF_FFFF) as u32;

                if (option64 & MACH64_MSG_VECTOR) != 0 {
                    // Vector mode: data_addr points to mach_msg_vector_t[count] (each 32 bytes:
                    // msgv_data: u64, msgv_rcv_addr: u64, msgv_send_size: u32, msgv_rcv_size: u32, ...)
                    let send_buf = self.vm.read_u64(data_addr).unwrap_or(0);
                    let rcv_buf_raw = self.vm.read_u64(data_addr + 8).unwrap_or(0);
                    let rcv_buf = if rcv_buf_raw != 0 { rcv_buf_raw } else { send_buf };
                    let v_send_sz = self.vm.read_u32(data_addr + 16).unwrap_or(send_size);
                    let v_rcv_sz = self.vm.read_u32(data_addr + 20).unwrap_or(rcv_size);
                    self.ctx.x[0] =
                        self.dispatch_mig_rpc(send_buf, v_send_sz, rcv_buf, v_rcv_sz, option64) as u64;
                } else {
                    self.ctx.x[0] =
                        self.dispatch_mig_rpc(data_addr, send_size, data_addr, rcv_size, option64) as u64;
                }
            }
            // thread_get_special_reply_port
            -50 => {
                self.ctx.x[0] = self.alloc_port() as u64;
            }
            // host_create_mach_voucher_trap
            -70 => {
                let out_ptr = self.ctx.x[3];
                let port = self.alloc_port();
                self.vm.write_u32(out_ptr, port);
                self.ctx.x[0] = 0;
            }
            // mach_timebase_info_trap(info_ptr)
            -89 => {
                let info_ptr = self.ctx.x[0];
                self.vm.write_u32(info_ptr, MACH_TIMEBASE_NUMER);
                self.vm.write_u32(info_ptr + 4, MACH_TIMEBASE_DENOM);
                self.ctx.x[0] = 0;
            }
            // mach_wait_until_trap
            -90 => {
                self.ctx.x[0] = 0;
            }
            _ => {
                if self.trace_syscalls {
                    eprintln!("[wsm] unhandled mach trap {trap}, returning KERN_SUCCESS");
                }
                self.ctx.x[0] = 0;
            }
        }
        Ok(())
    }

    /// Synchronous kernel MIG RPC dispatcher (used by `mach_msg_trap`, `mach_msg_overwrite_trap`,
    /// and `mach_msg2_trap`).
    pub fn dispatch_mig_rpc(
        &mut self,
        send_addr: u64,
        _send_size: u32,
        rcv_addr: u64,
        rcv_size: u32,
        _option64: u64,
    ) -> i32 {
        // mach_msg_header_t (24 bytes):
        //  0: msgh_bits (u32)
        //  4: msgh_size (u32)
        //  8: msgh_remote_port (u32)
        // 12: msgh_local_port (u32)
        // 16: msgh_voucher_port (u32)
        // 20: msgh_id (i32)
        let mut hdr = [0u8; 24];
        if !self.vm.read_bytes(send_addr, &mut hdr) {
            return 0x1000_0008; // MACH_SEND_INVALID_DATA
        }
        let local_port = u32::from_le_bytes(hdr[12..16].try_into().unwrap());
        let msgh_id = i32::from_le_bytes(hdr[20..24].try_into().unwrap());

        if self.trace_syscalls {
            eprintln!("[wsm] MIG RPC id={msgh_id} send={send_addr:#x} rcv={rcv_addr:#x} rcv_size={rcv_size}");
        }

        let reply_id = msgh_id + 100;
        let mut reply = vec![0u8; 128];
        let mut reply_bits: u32 = 0x0000_0012; // MACH_MSGH_BITS(MACH_MSG_TYPE_MOVE_SEND_ONCE=18, 0)
        let reply_len: usize;

        match msgh_id {
            // 200: host_info(host, flavor, info_out, count_inout)
            200 => {
                // NDR (8B) + RetCode (4B) + count (4B) + host_basic_info_data (48B)
                let flavor = self.vm.read_u32(send_addr + 32).unwrap_or(1);
                reply[32..36].copy_from_slice(&0u32.to_le_bytes()); // KERN_SUCCESS
                if flavor == 1 {
                    // HOST_BASIC_INFO (12 ints = 48 bytes)
                    reply[36..40].copy_from_slice(&12u32.to_le_bytes());
                    reply[40..44].copy_from_slice(&1u32.to_le_bytes()); // max_cpus
                    reply[44..48].copy_from_slice(&1u32.to_le_bytes()); // avail_cpus
                    reply[48..52].copy_from_slice(&(0x8000_0000u32).to_le_bytes()); // memory_size (capped 32b)
                    reply[52..56].copy_from_slice(&0x0100_000Cu32.to_le_bytes()); // CPU_TYPE_ARM64
                    reply[56..60].copy_from_slice(&2u32.to_le_bytes()); // CPU_SUBTYPE_ARM64E
                    reply[60..64].copy_from_slice(&1u32.to_le_bytes()); // cpu_threadtype
                    reply[64..68].copy_from_slice(&1u32.to_le_bytes()); // physical_cpu
                    reply[68..72].copy_from_slice(&1u32.to_le_bytes()); // physical_cpu_max
                    reply[72..76].copy_from_slice(&1u32.to_le_bytes()); // logical_cpu
                    reply[76..80].copy_from_slice(&1u32.to_le_bytes()); // logical_cpu_max
                    let mem64: u64 = 8u64 * 1024 * 1024 * 1024;
                    reply[80..88].copy_from_slice(&mem64.to_le_bytes());
                    reply_len = 88;
                } else {
                    reply[36..40].copy_from_slice(&0u32.to_le_bytes());
                    reply_len = 40;
                }
            }
            // 202: host_page_size -> 16384
            202 => {
                reply[32..36].copy_from_slice(&0u32.to_le_bytes());
                reply[36..40].copy_from_slice(&(GUEST_PAGE_SIZE as u32).to_le_bytes());
                reply_len = 40;
            }
            // 206: host_get_clock_service
            206 => {
                reply_bits |= MACH_MSGH_BITS_COMPLEX;
                // Complex reply: header (24) + body.msgh_descriptor_count=1 (4) + port_descriptor (12)
                reply[24..28].copy_from_slice(&1u32.to_le_bytes());
                reply[28..32].copy_from_slice(&MACH_PORT_CLOCK_REALTIME.to_le_bytes());
                reply[38] = MACH_MSG_TYPE_MOVE_SEND;
                reply[39] = MACH_MSG_PORT_DESCRIPTOR;
                reply_len = 40;
            }
            // 1000: clock_get_time
            1000 => {
                let (sec, usec) = self.clock.wall_time_sec_usec();
                reply[32..36].copy_from_slice(&0u32.to_le_bytes());
                reply[36..40].copy_from_slice(&(sec as u32).to_le_bytes());
                reply[40..44].copy_from_slice(&((usec as u32) * 1000).to_le_bytes());
                reply_len = 44;
            }
            // 3405: task_info(task, flavor, info_out, count_inout)
            3405 => {
                let flavor = self.vm.read_u32(send_addr + 32).unwrap_or(0);
                reply[32..36].copy_from_slice(&0u32.to_le_bytes());
                if flavor == 17 {
                    // TASK_DYLD_INFO: all_image_info_addr (8), all_image_info_size (8), all_image_info_format (4) = 5 ints (20 bytes)
                    reply[36..40].copy_from_slice(&5u32.to_le_bytes());
                    reply[40..48].copy_from_slice(&self.loaded.dyld_all_image_infos.to_le_bytes());
                    reply[48..56].copy_from_slice(&0x100u64.to_le_bytes());
                    reply[56..60].copy_from_slice(&1u32.to_le_bytes()); // TASK_DYLD_ALL_IMAGE_INFO_64
                    reply_len = 60;
                } else if flavor == 15 {
                    // TASK_AUDIT_TOKEN: audit_token_t { unsigned int val[8]; } (32 bytes = 8 ints)
                    // val[0]=auid, [1]=euid, [2]=egid, [3]=ruid, [4]=rgid, [5]=pid, [6]=asid, [7]=pidversion
                    reply[36..40].copy_from_slice(&8u32.to_le_bytes());
                    let tok: [u32; 8] = [
                        501,       // auid
                        501,       // euid
                        20,        // egid
                        501,       // ruid
                        20,        // rgid
                        GUEST_PID, // pid (100)
                        100001,    // asid
                        1,         // pidversion (must be non-zero for libxpc!)
                    ];
                    for (i, w) in tok.iter().enumerate() {
                        reply[40 + i * 4..44 + i * 4].copy_from_slice(&w.to_le_bytes());
                    }
                    reply_len = 72;
                } else {
                    reply[36..40].copy_from_slice(&0u32.to_le_bytes());
                    reply_len = 40;
                }
            }
            // 3409: task_get_special_port_from_user(task, which_port)
            // CRITICAL: For TASK_BOOTSTRAP_PORT (4), return KERN_SUCCESS with a complex message
            // carrying 1 port descriptor with name = MACH_PORT_NULL (0), disposition = MOVE_SEND (17).
            // `_libxpc_initializer()` treats MACH_PORT_NULL as standalone mode and skips launchd!
            3409 => {
                let which = self.vm.read_u32(send_addr + 32).unwrap_or(0);
                let port_name = match which {
                    4 => MACH_PORT_NULL, // TASK_BOOTSTRAP_PORT -> NULL
                    _ => MACH_PORT_NULL,
                };
                reply_bits |= MACH_MSGH_BITS_COMPLEX;
                // header (24B) + mach_msg_body_t (4B: count=1) + mach_msg_port_descriptor_t (12B):
                //   +28: name (u32) = 0 (MACH_PORT_NULL)
                //   +32: pad1 (u32) = 0
                //   +36: pad2 (u16) = 0
                //   +38: disposition (u8) = 17 (MACH_MSG_TYPE_MOVE_SEND)
                //   +39: type (u8) = 0 (MACH_MSG_PORT_DESCRIPTOR)
                reply[24..28].copy_from_slice(&1u32.to_le_bytes());
                reply[28..32].copy_from_slice(&port_name.to_le_bytes());
                reply[38] = MACH_MSG_TYPE_MOVE_SEND;
                reply[39] = MACH_MSG_PORT_DESCRIPTOR;
                reply_len = 40;
            }
            // 3418: semaphore_create(task, semaphore_out, policy, value) -> complex reply with 1 port descriptor
            3418 => {
                let sem_port = self.alloc_port();
                reply_bits |= MACH_MSGH_BITS_COMPLEX;
                reply[24..28].copy_from_slice(&1u32.to_le_bytes());
                reply[28..32].copy_from_slice(&sem_port.to_le_bytes());
                reply[38] = MACH_MSG_TYPE_MOVE_SEND;
                reply[39] = MACH_MSG_PORT_DESCRIPTOR;
                reply_len = 40;
            }
            // 3404, 3410, 3413, 3414, 3419, 3420, 3444, 8000, 8001 (task/semaphore_destroy/restartable ranges)
            3404 | 3410 | 3413 | 3414 | 3419 | 3420 | 3444 | 8000 | 8001 => {
                reply[32..36].copy_from_slice(&0u32.to_le_bytes());
                reply_len = 36;
            }
            // 4800: mach_vm_allocate
            4800 => {
                let req_addr = self.vm.read_u64(send_addr + 32).unwrap_or(0);
                let size = self.vm.read_u64(send_addr + 40).unwrap_or(GUEST_PAGE_SIZE);
                let flags = self.vm.read_u32(send_addr + 48).unwrap_or(1);
                let anywhere = (flags & 1) != 0;
                let res = if anywhere || req_addr == 0 {
                    self.vm.map_anon(req_addr, size, PROT_READ | PROT_WRITE, true)
                } else {
                    self.vm
                        .map_anon_fixed(req_addr, size, PROT_READ | PROT_WRITE, PROT_READ | PROT_WRITE | PROT_EXEC)
                };
                match res {
                    Ok(addr) => {
                        reply[32..36].copy_from_slice(&0u32.to_le_bytes());
                        reply[36..44].copy_from_slice(&addr.to_le_bytes());
                        reply_len = 44;
                    }
                    Err(_) => {
                        reply[32..36].copy_from_slice(&3u32.to_le_bytes());
                        reply_len = 36;
                    }
                }
            }
            // 4801: mach_vm_deallocate
            4801 => {
                let addr = self.vm.read_u64(send_addr + 32).unwrap_or(0);
                let size = self.vm.read_u64(send_addr + 40).unwrap_or(0);
                self.vm.unmap(addr, size);
                reply[32..36].copy_from_slice(&0u32.to_le_bytes());
                reply_len = 36;
            }
            // 4802: mach_vm_protect
            4802 => {
                let addr = self.vm.read_u64(send_addr + 32).unwrap_or(0);
                let size = self.vm.read_u64(send_addr + 40).unwrap_or(0);
                let new_prot = self.vm.read_u32(send_addr + 52).unwrap_or(PROT_READ);
                let _ = self.vm.protect(addr, size, new_prot);
                reply[32..36].copy_from_slice(&0u32.to_le_bytes());
                reply_len = 36;
            }
            // 4811: mach_vm_map(target, inout address, size, mask, flags, object, offset, copy, cur_prot, max_prot, inheritance)
            // Request layout (100 bytes, complex with 1 port descriptor):
            //   0..24: header, 24..28: body(count=1), 28..40: object port desc, 40..48: NDR,
            //   48..56: address, 56..64: size, 64..72: mask, 72..76: flags,
            //   76..84: offset, 84..88: copy, 88..92: cur_prot, 92..96: max_prot, 96..100: inheritance
            // Reply layout (44 bytes): header (24) + NDR (8) + RetCode (4) + address (8)
            4811 => {
                let req_addr = self.vm.read_u64(send_addr + 48).unwrap_or(0);
                let size = self.vm.read_u64(send_addr + 56).unwrap_or(GUEST_PAGE_SIZE);
                let mask = self.vm.read_u64(send_addr + 64).unwrap_or(0);
                let flags = self.vm.read_u32(send_addr + 72).unwrap_or(1);
                let cur_prot = self.vm.read_u32(send_addr + 88).unwrap_or(PROT_READ | PROT_WRITE);
                let max_prot = self
                    .vm
                    .read_u32(send_addr + 92)
                    .unwrap_or(PROT_READ | PROT_WRITE | PROT_EXEC);
                let anywhere = (flags & 1) != 0;
                let overwrite = (flags & 0x4000) != 0;
                let is_heap = ((flags >> 24) & 0xFF) != 0;
                if self.trace_syscalls {
                    eprintln!(
                        "[wsm] mach_vm_map(addr={req_addr:#x}, size={size:#x}, mask={mask:#x}, flags={flags:#x}, cur={cur_prot:#x}, max={max_prot:#x})"
                    );
                }
                let res = if anywhere || req_addr == 0 {
                    self.vm
                        .map_anon_aligned(req_addr, size, mask, cur_prot, max_prot | cur_prot, is_heap)
                } else if overwrite || self.vm.is_range_free(req_addr, size) {
                    self.vm
                        .map_anon_fixed(req_addr, size, cur_prot, max_prot | cur_prot)
                } else {
                    Err("range not free".into())
                };
                match res {
                    Ok(addr) => {
                        reply[32..36].copy_from_slice(&0u32.to_le_bytes()); // KERN_SUCCESS
                        reply[36..44].copy_from_slice(&addr.to_le_bytes());
                        reply_len = 44;
                    }
                    Err(e) => {
                        if self.trace_syscalls {
                            eprintln!("[wsm] mach_vm_map failed: {e}");
                        }
                        reply[32..36].copy_from_slice(&3u32.to_le_bytes()); // KERN_NO_SPACE
                        reply_len = 36;
                    }
                }
            }
            // 4803..=4825 catch-all (mach_vm_*)
            4803..=4810 | 4812..=4825 => {
                reply[32..36].copy_from_slice(&0u32.to_le_bytes());
                reply_len = 36;
            }
            _ => {
                reply[32..36].copy_from_slice(&0u32.to_le_bytes());
                reply_len = 36;
            }
        }

        // Fill mach_msg_header_t
        reply[0..4].copy_from_slice(&reply_bits.to_le_bytes());
        reply[4..8].copy_from_slice(&(reply_len as u32).to_le_bytes());
        reply[8..12].copy_from_slice(&0u32.to_le_bytes()); // remote
        reply[12..16].copy_from_slice(&local_port.to_le_bytes()); // local
        reply[16..20].copy_from_slice(&0u32.to_le_bytes()); // voucher
        reply[20..24].copy_from_slice(&reply_id.to_le_bytes());

        let write_len = reply_len.min(rcv_size as usize);
        if write_len > 0 && !self.vm.guest_write_bytes(rcv_addr, &reply[..write_len]) {
            return 0x1000_4003; // MACH_RCV_TOO_LARGE
        }
        0 // MACH_MSG_SUCCESS
    }

    fn handle_bsd_syscall(&mut self, cpu: &mut DynarmicCpu, raw_num: u32) -> Result<Option<i32>, String> {
        let (num, a0, a1, a2, a3, a4, a5) = if raw_num == 0 {
            (
                self.ctx.x[0] as u32,
                self.ctx.x[1],
                self.ctx.x[2],
                self.ctx.x[3],
                self.ctx.x[4],
                self.ctx.x[5],
                self.ctx.x[6],
            )
        } else {
            (
                raw_num,
                self.ctx.x[0],
                self.ctx.x[1],
                self.ctx.x[2],
                self.ctx.x[3],
                self.ctx.x[4],
                self.ctx.x[5],
            )
        };

        if self.trace_syscalls {
            eprintln!("[wsm] BSD #{num} ({a0:#x}, {a1:#x}, {a2:#x}, {a3:#x}, {a4:#x}, {a5:#x})");
        }

        match num {
            // exit(status)
            1 => return Ok(Some(a0 as i32)),
            // read(fd, buf, count) / read_nocancel
            3 | 396 => self.sys_read(a0 as i32, a1, a2 as usize),
            // write(fd, buf, count) / write_nocancel
            4 | 397 => self.sys_write(a0 as i32, a1, a2 as usize),
            // open(path, flags, mode) / open_nocancel
            5 | 398 => self.sys_openat(DARWIN_AT_FDCWD, a0, a1 as u32, a2 as u32),
            // close(fd) / close_nocancel
            6 | 399 => {
                if self.fds.remove(&(a0 as i32)).is_some() {
                    self.set_bsd_ok(0);
                } else {
                    self.set_bsd_err(EBADF);
                }
            }
            // chdir(path)
            12 => {
                if let Some(p) = self.vm.read_cstring(a0, 4096) {
                    match self.vfs.stat(&self.cwd, &p, true) {
                        Ok(st) if (st.mode & S_IFMT) == S_IFDIR => {
                            self.cwd = st.canonical_path;
                            self.set_bsd_ok(0);
                        }
                        Ok(_) => self.set_bsd_err(ENOTDIR),
                        Err(e) => self.set_bsd_err(e),
                    }
                } else {
                    self.set_bsd_err(EFAULT);
                }
            }
            // fchdir(fd)
            13 => {
                let target = match self.fds.get(&(a0 as i32)) {
                    Some(FdEntry {
                        kind: FdKind::Dir { guest_path, .. },
                        ..
                    }) => Ok(guest_path.clone()),
                    Some(_) => Err(ENOTDIR),
                    None => Err(EBADF),
                };
                match target {
                    Ok(p) => {
                        self.cwd = p;
                        self.set_bsd_ok(0);
                    }
                    Err(e) => self.set_bsd_err(e),
                }
            }
            // getpid
            20 => self.set_bsd_ok(GUEST_PID as u64),
            // getuid / geteuid / getgid / getegid
            24 | 25 | 43 | 47 => self.set_bsd_ok(0),
            // access(path, amode)
            33 => {
                if let Some(p) = self.vm.read_cstring(a0, 4096) {
                    match self.vfs.stat(&self.cwd, &p, true) {
                        Ok(_) => self.set_bsd_ok(0),
                        Err(e) => self.set_bsd_err(e),
                    }
                } else {
                    self.set_bsd_err(EFAULT);
                }
            }
            // getppid
            39 => self.set_bsd_ok(GUEST_PPID as u64),
            // dup / dup2
            41 => self.sys_dup(a0 as i32, None),
            90 => self.sys_dup(a0 as i32, Some(a1 as i32)),
            // sigaction / sigprocmask / __pthread_sigmask / sigaltstack
            46 | 48 | 53 | 329 => self.set_bsd_ok(0),
            // ioctl(fd, req, arg) -> ENOTTY for non-TTY
            54 => self.set_bsd_err(ENOTTY),
            // readlink(path, buf, bufsize)
            58 => self.sys_readlink(a0, a1, a2 as usize),
            // munmap(addr, len)
            73 => {
                self.vm.unmap(a0, a1);
                cpu.invalidate_cache_range(a0, align_up_16k(a1));
                self.set_bsd_ok(0);
            }
            // mprotect(addr, len, prot)
            74 => {
                let _ = self.vm.protect(a0, a1, a2 as u32);
                cpu.invalidate_cache_range(a0, align_up_16k(a1));
                self.set_bsd_ok(0);
            }
            // madvise
            75 => self.set_bsd_ok(0),
            // fcntl / fcntl_nocancel
            92 | 406 => self.sys_fcntl(a0 as i32, a1 as u32, a2),
            // gettimeofday(tp, tzp)
            116 => {
                let (sec, usec) = self.clock.wall_time_sec_usec();
                if a0 != 0 {
                    let mut tv = [0u8; 16];
                    tv[0..8].copy_from_slice(&sec.to_le_bytes());
                    tv[8..12].copy_from_slice(&usec.to_le_bytes());
                    self.vm.guest_write_bytes(a0, &tv);
                }
                if a1 != 0 {
                    let tz = [0u8; 8];
                    self.vm.guest_write_bytes(a1, &tz);
                }
                self.set_bsd_ok(0);
            }
            // readv / writev
            120 => self.sys_readv(a0 as i32, a1, a2 as usize),
            121 => self.sys_writev(a0 as i32, a1, a2 as usize),
            // pread / pread_nocancel
            153 | 414 => self.sys_pread(a0 as i32, a1, a2 as usize, a3 as i64),
            // csops / csops_audittoken
            169 | 170 => {
                let ops = a1 as u32;
                let useraddr = a2;
                let usersize = a3 as usize;
                if ops == 0 && useraddr != 0 && usersize >= 4 {
                    // CS_OPS_STATUS: CS_VALID | CS_ADHOC | CS_SIGNED
                    self.vm.write_u32(useraddr, 0x0000_0001);
                }
                self.set_bsd_ok(0);
            }
            // getrlimit / setrlimit
            194 => {
                let resource = a0 as u32;
                let rlp = a1;
                if rlp != 0 {
                    let (cur, max): (u64, u64) = match resource {
                        3 => (8 * 1024 * 1024, 64 * 1024 * 1024), // RLIMIT_STACK
                        8 => (10240, 10240),                      // RLIMIT_NOFILE
                        _ => (0x7FFF_FFFF_FFFF_FFFF, 0x7FFF_FFFF_FFFF_FFFF),
                    };
                    self.vm.write_u64(rlp, cur);
                    self.vm.write_u64(rlp + 8, max);
                }
                self.set_bsd_ok(0);
            }
            195 => self.set_bsd_ok(0),
            // mmap(addr, len, prot, flags, fd, offset)
            197 => self.sys_mmap(a0, a1, a2 as u32, a3 as u32, a4 as i32, a5),
            // lseek(fd, offset, whence)
            199 => self.sys_lseek(a0 as i32, a1 as i64, a2 as i32),
            // sysctl / sysctlbyname
            202 => self.sys_sysctl(a0, a1 as usize, a2, a3, a4, a5 as usize),
            274 => self.sys_sysctlbyname(a0, a1 as usize, a2, a3, a4, a5 as usize),
            // fsgetpath / fsgetpath_ext
            217 | 427 => self.sys_fsgetpath(a0, a1 as usize, a2, a3),
            // getattrlist / fgetattrlist
            220 | 228 => self.set_bsd_err(ENOTSUP),
            // getattrlistbulk(dirfd, attrlist, attrbuf, bufsize, options)
            461 => self.sys_getattrlistbulk(a0 as i32, a1, a2, a3 as usize, a4),
            // getxattr / listxattr
            234 | 240 => self.set_bsd_err(ENOATTR),
            // shared_region_check_np(start_address_ptr)
            294 => {
                if let Some(base) = self.loaded.shared_cache_base {
                    if a0 != 0 {
                        self.vm.write_u64(a0, base);
                    }
                    self.set_bsd_ok(0);
                } else {
                    self.set_bsd_err(EINVAL);
                }
            }
            // issetugid
            327 => self.set_bsd_ok(0),
            // proc_info(callnum, pid, flavor, arg, buffer, buffersize)
            336 => self.sys_proc_info(a0 as u32, a1 as i32, a2 as u32, a3, a4, a5 as usize),
            // stat64 / lstat64 / stat64_extended
            338 | 341 => self.sys_stat_path(DARWIN_AT_FDCWD, a0, a1, true),
            340 => self.sys_stat_path(DARWIN_AT_FDCWD, a0, a1, false),
            // fstat64
            339 => self.sys_fstat(a0 as i32, a1),
            // getdirentries64(fd, buf, bufsize, basep)
            344 => self.sys_getdirentries64(a0 as i32, a1, a2 as usize, a3),
            // statfs64 / fstatfs64
            345 | 346 => {
                if a1 != 0 {
                    self.write_statfs64(a1, "/");
                }
                self.set_bsd_ok(0);
            }
            // kqueue / guarded_kqueue_np
            362 | 443 => {
                let fd = self.alloc_fd(FdEntry {
                    kind: FdKind::Kqueue,
                    flags: 0,
                    cloexec: true,
                });
                self.set_bsd_ok(fd as u64);
            }
            // bsdthread_register / workq_open / workq_kernreturn / bsdthread_ctl / kqueue_workloop_ctl
            366 | 367 | 368 | 478 | 530 => self.set_bsd_ok(0),
            // thread_selfid
            372 => self.set_bsd_ok(1),
            // __mac_syscall(policy, call, arg)
            381 => {
                let policy = self.vm.read_cstring(a0, 128).unwrap_or_default();
                let call = a1 as i32;
                if policy == "AMFI" && call == 90 {
                    // AMFI_SYSCALL_GET_PROCESS_FLAGS -> permissive flags
                    if a2 != 0 {
                        self.vm.write_u64(a2, 0x3FF);
                    }
                    self.set_bsd_ok(0);
                } else {
                    self.set_bsd_ok(0);
                }
            }
            // audit_session_self
            428 => self.set_bsd_ok(0x503),
            // memorystatus_available_memory
            440 => self.set_bsd_ok(4u64 * 1024 * 1024 * 1024),
            // guarded_open_np(path, guard, guardflags, flags, mode)
            441 => self.sys_openat(DARWIN_AT_FDCWD, a0, a3 as u32, a4 as u32),
            // guarded_close_np(fd, guard)
            442 => {
                self.fds.remove(&(a0 as i32));
                self.set_bsd_ok(0);
            }
            // change_fdguard_np
            444 => self.set_bsd_ok(0),
            // openat(fd, path, flags, mode) / openat_nocancel (464)
            463 | 464 => self.sys_openat(a0 as i32, a1, a2 as u32, a3 as u32),
            // faccessat(fd, path, amode, flag)
            466 => {
                let base_dir = self.dir_for_atfd(a0 as i32);
                if let Some(p) = self.vm.read_cstring(a1, 4096) {
                    match self.vfs.stat(&base_dir, &p, true) {
                        Ok(_) => self.set_bsd_ok(0),
                        Err(e) => self.set_bsd_err(e),
                    }
                } else {
                    self.set_bsd_err(EFAULT);
                }
            }
            // fstatat (469) / fstatat64 (470)
            469 | 470 => {
                let follow = (a3 & 0x20) == 0; // AT_SYMLINK_NOFOLLOW = 0x20
                self.sys_stat_path(a0 as i32, a1, a2, follow);
            }
            // readlinkat(fd, path, buf, bufsize)
            473 => {
                let base_dir = self.dir_for_atfd(a0 as i32);
                if let Some(p) = self.vm.read_cstring(a1, 4096) {
                    match self.vfs.stat(&base_dir, &p, false) {
                        Ok(st) => {
                            if let Some(target) = st.symlink_target {
                                let bytes = target.as_bytes();
                                let n = bytes.len().min(a3 as usize);
                                if self.vm.guest_write_bytes(a2, &bytes[..n]) {
                                    self.set_bsd_ok(n as u64);
                                } else {
                                    self.set_bsd_err(EFAULT);
                                }
                            } else {
                                self.set_bsd_err(EINVAL);
                            }
                        }
                        Err(e) => self.set_bsd_err(e),
                    }
                } else {
                    self.set_bsd_err(EFAULT);
                }
            }
            // csrctl
            483 => self.set_bsd_err(EPERM),
            // getentropy(buf, buflen)
            500 => {
                let len = a1 as usize;
                if len > 256 {
                    self.set_bsd_err(EINVAL);
                } else {
                    let mut buf = vec![0u8; len];
                    for chunk in buf.chunks_mut(8) {
                        let r = self.next_rand_u64().to_le_bytes();
                        chunk.copy_from_slice(&r[..chunk.len()]);
                    }
                    self.vm.guest_write_bytes(a0, &buf);
                    self.set_bsd_ok(0);
                }
            }
            // ulock_wait / ulock_wake / ulock_wait2
            515 | 516 | 544 => self.set_bsd_ok(0),
            // terminate_with_payload (520) / abort_with_payload (521)
            520 | 521 => {
                let ns = a1;
                let code = a2;
                let reason = self
                    .vm
                    .read_cstring(a5, 512)
                    .unwrap_or_else(|| "<no reason>".into());
                eprintln!("[wsm] guest abort_with_payload(ns={ns:#x}, code={code:#x}): {reason}");
                return Ok(Some(134));
            }
            // os_fault_with_payload (529)
            529 => {
                let reason = self.vm.read_cstring(a4, 256).unwrap_or_default();
                if self.trace_syscalls {
                    eprintln!("[wsm] os_fault_with_payload: {reason}");
                }
                self.set_bsd_ok(0);
            }
            // objc_bp_assist_cfg_np
            551 => self.set_bsd_ok(0),
            _ => {
                if self.trace_syscalls {
                    eprintln!("[wsm] unhandled BSD syscall #{num}, returning ENOTSUP");
                }
                self.set_bsd_err(ENOTSUP);
            }
        }
        Ok(None)
    }

    fn dir_for_atfd(&self, dirfd: i32) -> String {
        if dirfd == DARWIN_AT_FDCWD {
            return self.cwd.clone();
        }
        if let Some(FdEntry {
            kind: FdKind::Dir { guest_path, .. },
            ..
        }) = self.fds.get(&dirfd)
        {
            return guest_path.clone();
        }
        self.cwd.clone()
    }

    fn sys_openat(&mut self, dirfd: i32, path_ptr: u64, flags: u32, _mode: u32) {
        let Some(raw_path) = self.vm.read_cstring(path_ptr, 4096) else {
            self.set_bsd_err(EFAULT);
            return;
        };
        let base_dir = self.dir_for_atfd(dirfd);
        let follow = (flags & 0x0100) == 0; // O_NOFOLLOW = 0x100
        let canonical = match self.vfs.resolve_path(&base_dir, &raw_path, follow) {
            Ok(p) => p,
            Err(e) => {
                self.set_bsd_err(e);
                return;
            }
        };

        // Virtual /dev/*
        match canonical.as_str() {
            "/dev/null" => {
                let fd = self.alloc_fd(FdEntry {
                    kind: FdKind::DevNull,
                    flags,
                    cloexec: (flags & 0x0100_0000) != 0,
                });
                self.set_bsd_ok(fd as u64);
                return;
            }
            "/dev/zero" => {
                let fd = self.alloc_fd(FdEntry {
                    kind: FdKind::DevZero,
                    flags,
                    cloexec: (flags & 0x0100_0000) != 0,
                });
                self.set_bsd_ok(fd as u64);
                return;
            }
            "/dev/urandom" | "/dev/random" => {
                let fd = self.alloc_fd(FdEntry {
                    kind: FdKind::DevRandom,
                    flags,
                    cloexec: (flags & 0x0100_0000) != 0,
                });
                self.set_bsd_ok(fd as u64);
                return;
            }
            _ => {}
        }

        let stat = match self.vfs.stat_canonical(&canonical) {
            Ok(st) => st,
            Err(_) if (flags & 0x0200) != 0 => {
                // O_CREAT in writable Data/ overlay
                let Some(host_p) = self.vfs.data_overlay_host_path(&canonical) else {
                    self.set_bsd_err(EPERM);
                    return;
                };
                if let Some(parent) = host_p.parent() {
                    let _ = std::fs::create_dir_all(parent);
                }
                let Ok(file) = OpenOptions::new()
                    .read(true)
                    .write(true)
                    .create(true)
                    .truncate((flags & 0x0400) != 0)
                    .open(&host_p)
                else {
                    self.set_bsd_err(EPERM);
                    return;
                };
                let Ok(st) = self.vfs.stat_canonical(&canonical) else {
                    self.set_bsd_err(ENOENT);
                    return;
                };
                let fd = self.alloc_fd(FdEntry {
                    kind: FdKind::File {
                        file,
                        guest_path: canonical,
                        stat: st,
                    },
                    flags,
                    cloexec: (flags & 0x0100_0000) != 0,
                });
                self.set_bsd_ok(fd as u64);
                return;
            }
            Err(e) => {
                self.set_bsd_err(e);
                return;
            }
        };

        if (stat.mode & S_IFMT) == S_IFDIR {
            let entries = self.vfs.read_dir(&canonical).unwrap_or_default();
            let fd = self.alloc_fd(FdEntry {
                kind: FdKind::Dir {
                    guest_path: canonical,
                    stat,
                    entries,
                    offset: 0,
                },
                flags,
                cloexec: (flags & 0x0100_0000) != 0,
            });
            self.set_bsd_ok(fd as u64);
            return;
        }

        let Some(host_path) = stat.host_path.clone() else {
            self.set_bsd_err(ENOENT);
            return;
        };
        let writable = (flags & 3) != 0 && self.vfs.data_overlay_host_path(&canonical).is_some();
        let file = OpenOptions::new()
            .read(true)
            .write(writable)
            .open(&host_path);
        match file {
            Ok(f) => {
                let fd = self.alloc_fd(FdEntry {
                    kind: FdKind::File {
                        file: f,
                        guest_path: canonical,
                        stat,
                    },
                    flags,
                    cloexec: (flags & 0x0100_0000) != 0,
                });
                self.set_bsd_ok(fd as u64);
            }
            Err(_) => self.set_bsd_err(ENOENT),
        }
    }

    fn sys_read(&mut self, fd: i32, buf_va: u64, count: usize) {
        let mut tmp = vec![0u8; count.min(16 * 1024 * 1024)];
        let res = match self.fds.get_mut(&fd) {
            None => Err(EBADF),
            Some(entry) => match &mut entry.kind {
                FdKind::DevNull | FdKind::Stdin => Ok(0),
                FdKind::DevZero => Ok(tmp.len()),
                FdKind::DevRandom => {
                    for chunk in tmp.chunks_mut(8) {
                        let r = 0x9E37_79B9_7F4A_7C15u64.to_le_bytes();
                        chunk.copy_from_slice(&r[..chunk.len()]);
                    }
                    Ok(tmp.len())
                }
                FdKind::File { file, .. } => file.read(&mut tmp).map_err(|_| EINVAL),
                FdKind::Dir { .. } => Err(EISDIR),
                _ => Err(EBADF),
            },
        };
        match res {
            Ok(n) => {
                if n > 0 && !self.vm.guest_write_bytes(buf_va, &tmp[..n]) {
                    self.set_bsd_err(EFAULT);
                } else {
                    self.set_bsd_ok(n as u64);
                }
            }
            Err(e) => self.set_bsd_err(e),
        }
    }

    fn sys_pread(&mut self, fd: i32, buf_va: u64, count: usize, offset: i64) {
        if offset < 0 {
            self.set_bsd_err(EINVAL);
            return;
        }
        let mut tmp = vec![0u8; count.min(16 * 1024 * 1024)];
        let res = match self.fds.get_mut(&fd) {
            None => Err(EBADF),
            Some(FdEntry {
                kind: FdKind::File { file, .. },
                ..
            }) => {
                let saved = file.stream_position().unwrap_or(0);
                let r = file
                    .seek(SeekFrom::Start(offset as u64))
                    .and_then(|_| file.read(&mut tmp))
                    .map_err(|_| EINVAL);
                let _ = file.seek(SeekFrom::Start(saved));
                r
            }
            _ => Err(EBADF),
        };
        match res {
            Ok(n) => {
                if n > 0 && !self.vm.guest_write_bytes(buf_va, &tmp[..n]) {
                    self.set_bsd_err(EFAULT);
                } else {
                    self.set_bsd_ok(n as u64);
                }
            }
            Err(e) => self.set_bsd_err(e),
        }
    }

    fn sys_write(&mut self, fd: i32, buf_va: u64, count: usize) {
        let mut data = vec![0u8; count.min(16 * 1024 * 1024)];
        if !data.is_empty() && !self.vm.guest_read_bytes(buf_va, &mut data) {
            self.set_bsd_err(EFAULT);
            return;
        }
        let capture = self.capture_stdio;
        match self.fds.get_mut(&fd) {
            None => self.set_bsd_err(EBADF),
            Some(entry) => match &mut entry.kind {
                FdKind::Stdout => {
                    self.stdout_buf.extend_from_slice(&data);
                    if !capture {
                        let _ = io::stdout().write_all(&data);
                        let _ = io::stdout().flush();
                    }
                    self.set_bsd_ok(data.len() as u64);
                }
                FdKind::Stderr => {
                    self.stderr_buf.extend_from_slice(&data);
                    if !capture {
                        let _ = io::stderr().write_all(&data);
                        let _ = io::stderr().flush();
                    }
                    self.set_bsd_ok(data.len() as u64);
                }
                FdKind::DevNull => self.set_bsd_ok(data.len() as u64),
                FdKind::File { file, .. } => match file.write(&data) {
                    Ok(n) => self.set_bsd_ok(n as u64),
                    Err(_) => self.set_bsd_err(EPERM),
                },
                _ => self.set_bsd_err(EBADF),
            },
        }
    }

    fn sys_readv(&mut self, fd: i32, iov_va: u64, iovcnt: usize) {
        let mut total = 0usize;
        for i in 0..iovcnt.min(1024) {
            let base = self.vm.read_u64(iov_va + (i * 16) as u64).unwrap_or(0);
            let len = self.vm.read_u64(iov_va + (i * 16 + 8) as u64).unwrap_or(0) as usize;
            if len == 0 {
                continue;
            }
            self.sys_read(fd, base, len);
            if (self.ctx.nzcv & (1 << 29)) != 0 {
                if total > 0 {
                    self.set_bsd_ok(total as u64);
                }
                return;
            }
            let got = self.ctx.x[0] as usize;
            total += got;
            if got < len {
                break;
            }
        }
        self.set_bsd_ok(total as u64);
    }

    fn sys_writev(&mut self, fd: i32, iov_va: u64, iovcnt: usize) {
        let mut total = 0usize;
        for i in 0..iovcnt.min(1024) {
            let base = self.vm.read_u64(iov_va + (i * 16) as u64).unwrap_or(0);
            let len = self.vm.read_u64(iov_va + (i * 16 + 8) as u64).unwrap_or(0) as usize;
            if len == 0 {
                continue;
            }
            self.sys_write(fd, base, len);
            if (self.ctx.nzcv & (1 << 29)) != 0 {
                return;
            }
            total += self.ctx.x[0] as usize;
        }
        self.set_bsd_ok(total as u64);
    }

    fn sys_lseek(&mut self, fd: i32, offset: i64, whence: i32) {
        let Some(entry) = self.fds.get_mut(&fd) else {
            self.set_bsd_err(EBADF);
            return;
        };
        let pos = match &mut entry.kind {
            FdKind::File { file, .. } => {
                let sf = match whence {
                    0 => SeekFrom::Start(offset.max(0) as u64),
                    1 => SeekFrom::Current(offset),
                    2 => SeekFrom::End(offset),
                    _ => {
                        self.set_bsd_err(EINVAL);
                        return;
                    }
                };
                file.seek(sf).map_err(|_| EINVAL)
            }
            FdKind::Dir { offset: dir_off, .. } => {
                if whence == 0 {
                    *dir_off = offset.max(0) as usize;
                    Ok(*dir_off as u64)
                } else {
                    Ok(*dir_off as u64)
                }
            }
            _ => Err(EBADF),
        };
        match pos {
            Ok(p) => self.set_bsd_ok(p),
            Err(e) => self.set_bsd_err(e),
        }
    }

    fn sys_dup(&mut self, oldfd: i32, newfd: Option<i32>) {
        let Some(orig) = self.fds.get(&oldfd) else {
            self.set_bsd_err(EBADF);
            return;
        };
        let cloned_kind = match &orig.kind {
            FdKind::Stdin => FdKind::Stdin,
            FdKind::Stdout => FdKind::Stdout,
            FdKind::Stderr => FdKind::Stderr,
            FdKind::DevNull => FdKind::DevNull,
            FdKind::DevZero => FdKind::DevZero,
            FdKind::DevRandom => FdKind::DevRandom,
            FdKind::Kqueue => FdKind::Kqueue,
            FdKind::File {
                file,
                guest_path,
                stat,
            } => match file.try_clone() {
                Ok(f) => FdKind::File {
                    file: f,
                    guest_path: guest_path.clone(),
                    stat: stat.clone(),
                },
                Err(_) => {
                    self.set_bsd_err(EBADF);
                    return;
                }
            },
            FdKind::Dir {
                guest_path,
                stat,
                entries,
                offset,
            } => FdKind::Dir {
                guest_path: guest_path.clone(),
                stat: stat.clone(),
                entries: entries.clone(),
                offset: *offset,
            },
        };
        let entry = FdEntry {
            kind: cloned_kind,
            flags: orig.flags,
            cloexec: false,
        };
        let target = match newfd {
            Some(n) => {
                self.fds.insert(n, entry);
                n
            }
            None => self.alloc_fd(entry),
        };
        self.set_bsd_ok(target as u64);
    }

    fn sys_fcntl(&mut self, fd: i32, cmd: u32, arg: u64) {
        match cmd {
            // F_DUPFD / F_DUPFD_CLOEXEC
            0 | 67 => {
                let min_fd = arg as i32;
                let mut target = min_fd.max(0);
                while self.fds.contains_key(&target) {
                    target += 1;
                }
                self.sys_dup(fd, Some(target));
                if cmd == 67
                    && let Some(e) = self.fds.get_mut(&target)
                {
                    e.cloexec = true;
                }
            }
            // F_GETFD
            1 => {
                if let Some(e) = self.fds.get(&fd) {
                    self.set_bsd_ok(u64::from(e.cloexec));
                } else {
                    self.set_bsd_err(EBADF);
                }
            }
            // F_SETFD
            2 => {
                if let Some(e) = self.fds.get_mut(&fd) {
                    e.cloexec = (arg & 1) != 0;
                    self.set_bsd_ok(0);
                } else {
                    self.set_bsd_err(EBADF);
                }
            }
            // F_GETFL
            3 => {
                if let Some(e) = self.fds.get(&fd) {
                    self.set_bsd_ok(e.flags as u64);
                } else {
                    self.set_bsd_err(EBADF);
                }
            }
            // F_SETFL
            4 => {
                if let Some(e) = self.fds.get_mut(&fd) {
                    e.flags = arg as u32;
                    self.set_bsd_ok(0);
                } else {
                    self.set_bsd_err(EBADF);
                }
            }
            // F_GETPATH (50) / F_GETPATH_NOFIRMLINK (102)
            50 | 102 => {
                let path = match self.fds.get(&fd) {
                    Some(FdEntry {
                        kind: FdKind::File { guest_path, .. } | FdKind::Dir { guest_path, .. },
                        ..
                    }) => Some(guest_path.clone()),
                    _ => None,
                };
                if let Some(p) = path {
                    let mut bytes = p.into_bytes();
                    bytes.push(0);
                    if self.vm.guest_write_bytes(arg, &bytes) {
                        self.set_bsd_ok(0);
                    } else {
                        self.set_bsd_err(EFAULT);
                    }
                } else {
                    self.set_bsd_err(EBADF);
                }
            }
            // F_ADDFILESIGS_RETURN (97) / F_ADDFILESIGS_FOR_DYLD_SIM (83) / F_CHECK_LV (98)
            61 | 83 | 97 | 98 | 105 => {
                // Report entire file signature accepted
                if cmd == 97 && arg != 0 {
                    // fsignatures_t: fs_file_start(8), fs_blob_start(8), fs_blob_size(8)
                    let file_size = self
                        .fds
                        .get(&fd)
                        .and_then(|e| match &e.kind {
                            FdKind::File { stat, .. } => Some(stat.size),
                            _ => None,
                        })
                        .unwrap_or(0);
                    self.vm.write_u64(arg, file_size);
                }
                self.set_bsd_ok(0);
            }
            _ => self.set_bsd_ok(0),
        }
    }

    fn sys_readlink(&mut self, path_va: u64, buf_va: u64, bufsize: usize) {
        let Some(raw_path) = self.vm.read_cstring(path_va, 4096) else {
            self.set_bsd_err(EFAULT);
            return;
        };
        match self.vfs.stat(&self.cwd, &raw_path, false) {
            Ok(st) => {
                if let Some(target) = st.symlink_target {
                    let bytes = target.as_bytes();
                    let n = bytes.len().min(bufsize);
                    if self.vm.guest_write_bytes(buf_va, &bytes[..n]) {
                        self.set_bsd_ok(n as u64);
                    } else {
                        self.set_bsd_err(EFAULT);
                    }
                } else {
                    self.set_bsd_err(EINVAL);
                }
            }
            Err(e) => self.set_bsd_err(e),
        }
    }

    fn sys_stat_path(&mut self, dirfd: i32, path_va: u64, stat_va: u64, follow: bool) {
        let Some(raw_path) = self.vm.read_cstring(path_va, 4096) else {
            self.set_bsd_err(EFAULT);
            return;
        };
        let base_dir = self.dir_for_atfd(dirfd);
        match self.vfs.stat(&base_dir, &raw_path, follow) {
            Ok(st) => {
                let buf = encode_darwin_stat64(&st);
                if self.vm.guest_write_bytes(stat_va, &buf) {
                    self.set_bsd_ok(0);
                } else {
                    self.set_bsd_err(EFAULT);
                }
            }
            Err(e) => self.set_bsd_err(e),
        }
    }

    fn sys_fstat(&mut self, fd: i32, stat_va: u64) {
        let st = match self.fds.get(&fd) {
            None => {
                self.set_bsd_err(EBADF);
                return;
            }
            Some(entry) => match &entry.kind {
                FdKind::File { stat, .. } | FdKind::Dir { stat, .. } => stat.clone(),
                _ => GuestStat {
                    canonical_path: "/dev/null".into(),
                    host_path: None,
                    dev: 1,
                    ino: (fd as u64) + 1,
                    mode: 0o020666,
                    uid: 0,
                    gid: 0,
                    size: 0,
                    bsd_flags: 0,
                    symlink_target: None,
                },
            },
        };
        let buf = encode_darwin_stat64(&st);
        if self.vm.guest_write_bytes(stat_va, &buf) {
            self.set_bsd_ok(0);
        } else {
            self.set_bsd_err(EFAULT);
        }
    }

    fn sys_getattrlistbulk(
        &mut self,
        fd: i32,
        attrlist_va: u64,
        buf_va: u64,
        bufsize: usize,
        options: u64,
    ) {
        // struct attrlist (24 bytes):
        //   0: bitmapcount (u16) = 5
        //   2: reserved (u16)
        //   4: commonattr (u32)
        //   8: volattr (u32)
        //   12: dirattr (u32)
        //   16: fileattr (u32)
        //   20: forkattr (u32)
        let commonattr = self.vm.read_u32(attrlist_va + 4).unwrap_or(0);
        let dirattr = self.vm.read_u32(attrlist_va + 12).unwrap_or(0);
        let fileattr = self.vm.read_u32(attrlist_va + 16).unwrap_or(0);
        if self.trace_syscalls {
            eprintln!(
                "[wsm] getattrlistbulk(fd={fd}, common={commonattr:#x}, dir={dirattr:#x}, file={fileattr:#x}, opts={options:#x})"
            );
        }
        // Only ATTR_CMN_RETURNED_ATTRS (0x80000000) is required when FSOPT_PACK_INVAL_ATTRS is not
        // needed, OR we can encode all standard fts_build attributes directly!
        let Some(FdEntry {
            kind: FdKind::Dir { guest_path, entries, offset, .. },
            ..
        }) = self.fds.get_mut(&fd)
        else {
            self.set_bsd_err(EBADF);
            return;
        };
        let dir_path = guest_path.clone();
        // Skip "." and ".." as Darwin getattrlistbulk never returns "." or "..".
        while *offset < entries.len()
            && (entries[*offset].name == "." || entries[*offset].name == "..")
        {
            *offset += 1;
        }
        if *offset >= entries.len() {
            self.set_bsd_ok(0);
            return;
        }

        // Snapshot remaining entries so we can call self.vfs.stat() cleanly.
        let start_idx = *offset;
        let snapshot: Vec<(String, u64, u8)> = entries[start_idx..]
            .iter()
            .filter(|e| e.name != "." && e.name != "..")
            .map(|e| (e.name.clone(), e.ino, e.d_type))
            .collect();

        // Standard Darwin attribute bits (sys/attr.h):
        const ATTR_CMN_NAME: u32 = 0x0000_0001;
        const ATTR_CMN_DEVID: u32 = 0x0000_0002;
        const ATTR_CMN_OBJTYPE: u32 = 0x0000_0008;
        const ATTR_CMN_OBJTAG: u32 = 0x0000_0010;
        const ATTR_CMN_OBJID: u32 = 0x0000_0020;
        const ATTR_CMN_CRTIME: u32 = 0x0000_0200;
        const ATTR_CMN_MODTIME: u32 = 0x0000_0400;
        const ATTR_CMN_CHGTIME: u32 = 0x0000_0800;
        const ATTR_CMN_ACCTIME: u32 = 0x0000_1000;
        const ATTR_CMN_OWNERID: u32 = 0x0000_4000;
        const ATTR_CMN_GRPID: u32 = 0x0000_8000;
        const ATTR_CMN_ACCESSMASK: u32 = 0x0001_0000;
        const ATTR_CMN_FLAGS: u32 = 0x0004_0000;
        const ATTR_CMN_USERACCESS: u32 = 0x0020_0000;
        const ATTR_CMN_FILEID: u32 = 0x0200_0000;
        const ATTR_CMN_PARENTID: u32 = 0x0400_0000;
        const ATTR_CMN_RETURNED_ATTRS: u32 = 0x8000_0000;

        const ATTR_DIR_LINKCOUNT: u32 = 0x0000_0001;
        const ATTR_DIR_ENTRYCOUNT: u32 = 0x0000_0002;
        const ATTR_DIR_IOBLOCKSIZE: u32 = 0x0000_0008;
        const ATTR_DIR_DATALENGTH: u32 = 0x0000_0010;
        const ATTR_DIR_ALLOCSIZE: u32 = 0x0000_0020;

        const ATTR_FILE_LINKCOUNT: u32 = 0x0000_0001;
        const ATTR_FILE_TOTALSIZE: u32 = 0x0000_0002;
        const ATTR_FILE_ALLOCSIZE: u32 = 0x0000_0004;
        const ATTR_FILE_IOBLOCKSIZE: u32 = 0x0000_0008;
        const ATTR_FILE_DEVTYPE: u32 = 0x0000_0020;
        const ATTR_FILE_DATALENGTH: u32 = 0x0000_0200;
        const ATTR_FILE_DATAALLOCSIZE: u32 = 0x0000_0400;

        let mut out = Vec::new();
        let mut count = 0u64;
        let mut consumed = 0usize;

        for (name, ino, d_type) in &snapshot {
            let child_path = if dir_path == "/" {
                format!("/{name}")
            } else {
                format!("{dir_path}/{name}")
            };
            let st = self.vfs.stat(&dir_path, name, false).ok();
            let is_dir = st
                .as_ref()
                .map(|s| (s.mode & S_IFMT) == S_IFDIR)
                .unwrap_or(*d_type == 4);
            let is_lnk = st
                .as_ref()
                .map(|s| (s.mode & S_IFMT) == 0o120000)
                .unwrap_or(*d_type == 10);
            let fsobj_type: u32 = if is_dir {
                2 // VDIR
            } else if is_lnk {
                5 // VLNK
            } else {
                1 // VREG
            };
            let mode = st.as_ref().map(|s| s.mode as u32).unwrap_or(if is_dir { 0o040755 } else { 0o100755 });
            let size = st.as_ref().map(|s| s.size).unwrap_or(0);
            let dev = st.as_ref().map(|s| s.dev).unwrap_or(1);
            let uid = st.as_ref().map(|s| s.uid).unwrap_or(0);
            let gid = st.as_ref().map(|s| s.gid).unwrap_or(0);
            let mtime: i64 = 1_700_000_000;
            let _ = &child_path;

            let mut rec = Vec::with_capacity(128);
            rec.extend_from_slice(&0u32.to_le_bytes()); // length placeholder

            // Compute returned attribute bitmask (only emit what we support)
            let supported_cmn = commonattr
                & (ATTR_CMN_RETURNED_ATTRS
                    | ATTR_CMN_NAME
                    | ATTR_CMN_DEVID
                    | ATTR_CMN_OBJTYPE
                    | ATTR_CMN_OBJTAG
                    | ATTR_CMN_OBJID
                    | ATTR_CMN_CRTIME
                    | ATTR_CMN_MODTIME
                    | ATTR_CMN_CHGTIME
                    | ATTR_CMN_ACCTIME
                    | ATTR_CMN_OWNERID
                    | ATTR_CMN_GRPID
                    | ATTR_CMN_ACCESSMASK
                    | ATTR_CMN_FLAGS
                    | ATTR_CMN_USERACCESS
                    | ATTR_CMN_FILEID
                    | ATTR_CMN_PARENTID);
            let supported_dir = if is_dir {
                dirattr
                    & (ATTR_DIR_LINKCOUNT
                        | ATTR_DIR_ENTRYCOUNT
                        | ATTR_DIR_IOBLOCKSIZE
                        | ATTR_DIR_DATALENGTH
                        | ATTR_DIR_ALLOCSIZE)
            } else {
                0
            };
            let supported_file = if !is_dir {
                fileattr
                    & (ATTR_FILE_LINKCOUNT
                        | ATTR_FILE_TOTALSIZE
                        | ATTR_FILE_ALLOCSIZE
                        | ATTR_FILE_IOBLOCKSIZE
                        | ATTR_FILE_DEVTYPE
                        | ATTR_FILE_DATALENGTH
                        | ATTR_FILE_DATAALLOCSIZE)
            } else {
                0
            };

            // 1. ATTR_CMN_RETURNED_ATTRS (20 bytes: 5 x u32) is ALWAYS first if requested!
            if (supported_cmn & ATTR_CMN_RETURNED_ATTRS) != 0 {
                rec.extend_from_slice(&supported_cmn.to_le_bytes());
                rec.extend_from_slice(&0u32.to_le_bytes()); // volattr
                rec.extend_from_slice(&supported_dir.to_le_bytes());
                rec.extend_from_slice(&supported_file.to_le_bytes());
                rec.extend_from_slice(&0u32.to_le_bytes()); // forkattr
            }

            // Placeholder offset for ATTR_CMN_NAME attrreference_t (8 bytes: i32 offset, u32 len)
            let mut name_ref_pos = None;
            if (supported_cmn & ATTR_CMN_NAME) != 0 {
                name_ref_pos = Some(rec.len());
                rec.extend_from_slice(&0u64.to_le_bytes());
            }
            if (supported_cmn & ATTR_CMN_DEVID) != 0 {
                rec.extend_from_slice(&dev.to_le_bytes());
            }
            if (supported_cmn & ATTR_CMN_OBJTYPE) != 0 {
                rec.extend_from_slice(&fsobj_type.to_le_bytes());
            }
            if (supported_cmn & ATTR_CMN_OBJTAG) != 0 {
                rec.extend_from_slice(&26u32.to_le_bytes()); // VT_APFS
            }
            if (supported_cmn & ATTR_CMN_OBJID) != 0 {
                rec.extend_from_slice(&(*ino as u32).to_le_bytes());
                rec.extend_from_slice(&((*ino >> 32) as u32).to_le_bytes());
            }
            for flag in [ATTR_CMN_CRTIME, ATTR_CMN_MODTIME, ATTR_CMN_CHGTIME, ATTR_CMN_ACCTIME] {
                if (supported_cmn & flag) != 0 {
                    // struct timespec (16 bytes on 64-bit)
                    rec.extend_from_slice(&mtime.to_le_bytes());
                    rec.extend_from_slice(&0i64.to_le_bytes());
                }
            }
            if (supported_cmn & ATTR_CMN_OWNERID) != 0 {
                rec.extend_from_slice(&uid.to_le_bytes());
            }
            if (supported_cmn & ATTR_CMN_GRPID) != 0 {
                rec.extend_from_slice(&gid.to_le_bytes());
            }
            if (supported_cmn & ATTR_CMN_ACCESSMASK) != 0 {
                rec.extend_from_slice(&mode.to_le_bytes());
            }
            if (supported_cmn & ATTR_CMN_FLAGS) != 0 {
                rec.extend_from_slice(&0u32.to_le_bytes());
            }
            if (supported_cmn & ATTR_CMN_USERACCESS) != 0 {
                rec.extend_from_slice(&5u32.to_le_bytes()); // R_OK | X_OK
            }
            if (supported_cmn & ATTR_CMN_FILEID) != 0 {
                rec.extend_from_slice(&ino.to_le_bytes());
            }
            if (supported_cmn & ATTR_CMN_PARENTID) != 0 {
                rec.extend_from_slice(&2u64.to_le_bytes());
            }

            // Dir attributes
            if (supported_dir & ATTR_DIR_LINKCOUNT) != 0 {
                rec.extend_from_slice(&2u32.to_le_bytes());
            }
            if (supported_dir & ATTR_DIR_ENTRYCOUNT) != 0 {
                rec.extend_from_slice(&0u32.to_le_bytes());
            }
            if (supported_dir & ATTR_DIR_IOBLOCKSIZE) != 0 {
                rec.extend_from_slice(&(GUEST_PAGE_SIZE as u32).to_le_bytes());
            }
            if (supported_dir & ATTR_DIR_DATALENGTH) != 0 {
                rec.extend_from_slice(&size.to_le_bytes());
            }
            if (supported_dir & ATTR_DIR_ALLOCSIZE) != 0 {
                rec.extend_from_slice(&((size + 4095) & !4095).to_le_bytes());
            }

            // File attributes
            if (supported_file & ATTR_FILE_LINKCOUNT) != 0 {
                rec.extend_from_slice(&1u32.to_le_bytes());
            }
            if (supported_file & ATTR_FILE_TOTALSIZE) != 0 {
                rec.extend_from_slice(&size.to_le_bytes());
            }
            if (supported_file & ATTR_FILE_ALLOCSIZE) != 0 {
                rec.extend_from_slice(&((size + 4095) & !4095).to_le_bytes());
            }
            if (supported_file & ATTR_FILE_IOBLOCKSIZE) != 0 {
                rec.extend_from_slice(&(GUEST_PAGE_SIZE as u32).to_le_bytes());
            }
            if (supported_file & ATTR_FILE_DEVTYPE) != 0 {
                rec.extend_from_slice(&0u32.to_le_bytes());
            }
            if (supported_file & ATTR_FILE_DATALENGTH) != 0 {
                rec.extend_from_slice(&size.to_le_bytes());
            }
            if (supported_file & ATTR_FILE_DATAALLOCSIZE) != 0 {
                rec.extend_from_slice(&((size + 4095) & !4095).to_le_bytes());
            }

            // Variable-length name data
            if let Some(pos) = name_ref_pos {
                let name_off = (rec.len() - pos) as i32;
                let nb = name.as_bytes();
                let name_len = (nb.len() + 1) as u32;
                rec[pos..pos + 4].copy_from_slice(&name_off.to_le_bytes());
                rec[pos + 4..pos + 8].copy_from_slice(&name_len.to_le_bytes());
                rec.extend_from_slice(nb);
                rec.push(0);
            }

            // Pad record length to 4-byte (or 8-byte) alignment
            while (rec.len() & 7) != 0 {
                rec.push(0);
            }
            let rec_len = rec.len() as u32;
            rec[0..4].copy_from_slice(&rec_len.to_le_bytes());

            if out.len() + rec.len() > bufsize {
                if count == 0 {
                    self.set_bsd_err(ERANGE);
                    return;
                }
                break;
            }
            out.extend_from_slice(&rec);
            count += 1;
            consumed += 1;
        }

        // Advance directory offset past consumed entries (and any skipped "." / "..")
        if let Some(FdEntry {
            kind: FdKind::Dir { entries, offset, .. },
            ..
        }) = self.fds.get_mut(&fd)
        {
            let mut rem = consumed;
            while *offset < entries.len() && rem > 0 {
                if entries[*offset].name != "." && entries[*offset].name != ".." {
                    rem -= 1;
                }
                *offset += 1;
            }
        }

        if !out.is_empty() && !self.vm.guest_write_bytes(buf_va, &out) {
            self.set_bsd_err(EFAULT);
            return;
        }
        self.set_bsd_ok(count);
    }

    fn sys_getdirentries64(&mut self, fd: i32, buf_va: u64, bufsize: usize, basep_va: u64) {
        let Some(FdEntry {
            kind: FdKind::Dir { entries, offset, .. },
            ..
        }) = self.fds.get_mut(&fd)
        else {
            self.set_bsd_err(EBADF);
            return;
        };

        let mut out = Vec::new();
        while *offset < entries.len() {
            let e = &entries[*offset];
            let name_bytes = e.name.as_bytes();
            // struct dirent (64-bit ino, Darwin):
            //  0: d_ino (u64)
            //  8: d_seekoff (u64)
            // 16: d_reclen (u16)
            // 18: d_namlen (u16)
            // 20: d_type (u8)
            // 21: d_name[namlen + 1], padded to 8-byte alignment
            let raw_len = 21 + name_bytes.len() + 1;
            let reclen = (raw_len + 7) & !7;
            if out.len() + reclen > bufsize {
                if out.is_empty() {
                    self.set_bsd_err(EINVAL);
                    return;
                }
                break;
            }
            let start = out.len();
            out.resize(start + reclen, 0);
            out[start..start + 8].copy_from_slice(&e.ino.to_le_bytes());
            out[start + 8..start + 16].copy_from_slice(&((*offset as u64) + 1).to_le_bytes());
            out[start + 16..start + 18].copy_from_slice(&(reclen as u16).to_le_bytes());
            out[start + 18..start + 20].copy_from_slice(&(name_bytes.len() as u16).to_le_bytes());
            out[start + 20] = e.d_type;
            out[start + 21..start + 21 + name_bytes.len()].copy_from_slice(name_bytes);
            *offset += 1;
        }
        let next_pos = *offset as u64;
        if basep_va != 0 {
            self.vm.write_u64(basep_va, next_pos);
        }
        if !out.is_empty() && !self.vm.guest_write_bytes(buf_va, &out) {
            self.set_bsd_err(EFAULT);
            return;
        }
        self.set_bsd_ok(out.len() as u64);
    }

    fn sys_fsgetpath(&mut self, buf_va: u64, bufsize: usize, fsid_va: u64, objid: u64) {
        let dev = self.vm.read_u32(fsid_va).unwrap_or(0);
        let path = self
            .vfs
            .path_for_dev_ino(dev, objid)
            .map(ToString::to_string);
        match path {
            Some(p) => {
                let mut bytes = p.into_bytes();
                bytes.push(0);
                if bytes.len() > bufsize {
                    self.set_bsd_err(ERANGE);
                    return;
                }
                if self.vm.guest_write_bytes(buf_va, &bytes) {
                    self.set_bsd_ok(bytes.len() as u64);
                } else {
                    self.set_bsd_err(EFAULT);
                }
            }
            None => self.set_bsd_err(ENOENT),
        }
    }

    fn sys_mmap(&mut self, addr: u64, len: u64, prot: u32, flags: u32, fd: i32, offset: u64) {
        if len == 0 {
            self.set_bsd_err(EINVAL);
            return;
        }
        let fixed = (flags & MAP_FIXED) != 0;
        let anon = (flags & MAP_ANON) != 0 || fd < 0;

        if anon {
            let res = if fixed {
                self.vm
                    .map_anon_fixed(addr, len, prot, PROT_READ | PROT_WRITE | PROT_EXEC)
            } else {
                self.vm.map_anon(addr, len, prot, false)
            };
            match res {
                Ok(va) => self.set_bsd_ok(va),
                Err(_) => self.set_bsd_err(ENOMEM),
            }
            return;
        }

        let host_path = match self.fds.get(&fd) {
            Some(FdEntry {
                kind: FdKind::File { stat, .. },
                ..
            }) => stat.host_path.clone(),
            _ => None,
        };
        let Some(host_path) = host_path else {
            self.set_bsd_err(EBADF);
            return;
        };
        let Ok(mf) = MappedFile::open_readonly(&host_path) else {
            self.set_bsd_err(EEXIST);
            return;
        };
        let target_va = if fixed {
            addr
        } else {
            match self.vm.find_free_range(len, addr, false) {
                Some(va) => va,
                None => {
                    self.set_bsd_err(ENOMEM);
                    return;
                }
            }
        };
        let cow = (prot & PROT_WRITE) != 0;
        match self.vm.map_file_fixed(
            target_va,
            len,
            mf,
            offset,
            prot,
            PROT_READ | PROT_WRITE | PROT_EXEC,
            cow,
        ) {
            Ok(va) => self.set_bsd_ok(va),
            Err(_) => self.set_bsd_err(ENOMEM),
        }
    }

    fn sys_sysctl(
        &mut self,
        name_va: u64,
        namelen: usize,
        oldp: u64,
        oldlenp: u64,
        newp: u64,
        newlen: usize,
    ) {
        if namelen == 0 || namelen > 16 {
            self.set_bsd_err(EINVAL);
            return;
        }
        let mut mib = Vec::with_capacity(namelen);
        for i in 0..namelen {
            let Some(v) = self.vm.read_u32(name_va + (i * 4) as u64) else {
                self.set_bsd_err(EFAULT);
                return;
            };
            mib.push(v as i32);
        }

        // sysctl.name2oid = [0, 3]
        if mib.len() >= 2 && mib[0] == 0 && mib[1] == 3 {
            let key = self.vm.read_cstring(newp, newlen.min(256)).unwrap_or_default();
            if self.trace_syscalls {
                eprintln!("[wsm] sysctl name2oid key='{key}'");
            }
            if let Some(oid) = sysctl_name_to_oid(&key) {
                let bytes: Vec<u8> = oid.iter().flat_map(|x| x.to_le_bytes()).collect();
                self.write_sysctl_out(oldp, oldlenp, &bytes);
            } else {
                self.set_bsd_err(ENOENT);
            }
            return;
        }
        if self.trace_syscalls {
            eprintln!("[wsm] sysctl mib={mib:?}");
        }

        let bytes = match mib.as_slice() {
            // CTL_KERN (1)
            [1, 1] => Some(b"Darwin\0".to_vec()),                  // kern.ostype
            [1, 2] => Some(b"26.3.0\0".to_vec()),                  // kern.osrelease
            [1, 3] => Some(20260301u32.to_le_bytes().to_vec()),    // kern.osrev
            [1, 4] => Some(b"Darwin Kernel Version 26.3.0: WSM ARM64\0".to_vec()),
            [1, 8] => Some(4096u32.to_le_bytes().to_vec()),        // kern.argmax (262144)
            [1, 10] => Some(b"wsm-mac\0".to_vec()),                // kern.hostname
            [1, 21] => {
                // kern.boottime (struct timeval: 16 bytes)
                let bt_sec = (self.clock.boot_time_usec() / 1_000_000) as i64;
                let mut b = [0u8; 16];
                b[0..8].copy_from_slice(&bt_sec.to_le_bytes());
                Some(b.to_vec())
            }
            [1, 65] => Some(b"26C62\0".to_vec()),                  // kern.osversion
            // CTL_HW (6)
            [6, 1] => Some(b"arm64\0".to_vec()),                   // hw.machine
            [6, 2] => Some(b"MacBookAir10,1\0".to_vec()),          // hw.model
            [6, 3] | [6, 25] => Some(1u32.to_le_bytes().to_vec()), // hw.ncpu / hw.activecpu
            [6, 7] => Some((GUEST_PAGE_SIZE as u32).to_le_bytes().to_vec()), // hw.pagesize
            [6, 24] => Some((8u64 * 1024 * 1024 * 1024).to_le_bytes().to_vec()), // hw.memsize
            [6, 108] => Some(64u32.to_le_bytes().to_vec()),        // hw.cachelinesize
            // Synthetic OIDs for named queries
            [99, 1] => Some(0u32.to_le_bytes().to_vec()),          // vm.malloc_ranges -> 0 (disabled)
            [99, 2] => Some(0u32.to_le_bytes().to_vec()),          // security.mac.amfi.developer_mode_status
            _ => None,
        };

        match bytes {
            Some(b) => self.write_sysctl_out(oldp, oldlenp, &b),
            None => self.set_bsd_err(ENOENT),
        }
    }

    fn sys_sysctlbyname(
        &mut self,
        name_va: u64,
        name_len: usize,
        oldp: u64,
        oldlenp: u64,
        _newp: u64,
        _newlen: usize,
    ) {
        let key = self
            .vm
            .read_cstring(name_va, name_len.max(1).min(256))
            .unwrap_or_default();
        let val: Option<Vec<u8>> = match key.as_str() {
            "kern.ostype" => Some(b"Darwin\0".to_vec()),
            "kern.osrelease" => Some(b"26.3.0\0".to_vec()),
            "kern.osversion" => Some(b"26C62\0".to_vec()),
            "kern.osproductversion" => Some(b"27.3\0".to_vec()),
            "hw.machine" => Some(b"arm64\0".to_vec()),
            "hw.model" => Some(b"MacBookAir10,1\0".to_vec()),
            "hw.ncpu" | "hw.activecpu" | "hw.physicalcpu" | "hw.logicalcpu" => {
                Some(1u32.to_le_bytes().to_vec())
            }
            "hw.pagesize" | "vm.pagesize" => {
                Some((GUEST_PAGE_SIZE as u32).to_le_bytes().to_vec())
            }
            "hw.memsize" => Some((8u64 * 1024 * 1024 * 1024).to_le_bytes().to_vec()),
            "hw.cachelinesize" => Some(64u32.to_le_bytes().to_vec()),
            "vm.malloc_ranges" => Some(0u32.to_le_bytes().to_vec()),
            _ => None,
        };
        match val {
            Some(b) => self.write_sysctl_out(oldp, oldlenp, &b),
            None => self.set_bsd_err(ENOENT),
        }
    }

    fn write_sysctl_out(&mut self, oldp: u64, oldlenp: u64, data: &[u8]) {
        if oldp == 0 {
            if oldlenp != 0 {
                self.vm.write_u64(oldlenp, data.len() as u64);
            }
            self.set_bsd_ok(0);
            return;
        }
        let cap = if oldlenp != 0 {
            self.vm.read_u64(oldlenp).unwrap_or(0) as usize
        } else {
            data.len()
        };
        let to_copy = data.len().min(cap);
        if to_copy > 0 {
            self.vm.guest_write_bytes(oldp, &data[..to_copy]);
        }
        if oldlenp != 0 {
            self.vm.write_u64(oldlenp, data.len() as u64);
        }
        if cap < data.len() {
            self.set_bsd_err(ENOMEM);
        } else {
            self.set_bsd_ok(0);
        }
    }

    fn sys_proc_info(
        &mut self,
        callnum: u32,
        _pid: i32,
        flavor: u32,
        _arg: u64,
        buf_va: u64,
        bufsize: usize,
    ) {
        // PROC_INFO_CALL_PIDINFO (2), PROC_PIDPATHINFO (11)
        if callnum == 2 && flavor == 11 {
            let mut bytes = self.loaded.canonical_exe_path.as_bytes().to_vec();
            bytes.push(0);
            let n = bytes.len().min(bufsize);
            self.vm.guest_write_bytes(buf_va, &bytes[..n]);
            self.set_bsd_ok(n as u64);
        } else if callnum == 2 {
            if buf_va != 0 && bufsize > 0 {
                let zeros = vec![0u8; bufsize.min(4096)];
                self.vm.guest_write_bytes(buf_va, &zeros);
            }
            self.set_bsd_ok(0);
        } else {
            // Do NOT clobber input buffers (e.g. callnum=15 PROC_INFO_CALL_SET_DYLD_INFO passes
            // a pointer to `dyld_all_image_infos`).
            self.set_bsd_ok(0);
        }
    }

    fn write_statfs64(&mut self, buf_va: u64, mount_on: &str) {
        // struct statfs (Darwin 64-bit): 2168 bytes
        let mut buf = vec![0u8; 2168];
        buf[0..4].copy_from_slice(&(GUEST_PAGE_SIZE as u32).to_le_bytes()); // f_bsize
        buf[4..8].copy_from_slice(&(GUEST_PAGE_SIZE as u32).to_le_bytes()); // f_iosize
        buf[8..16].copy_from_slice(&1_000_000u64.to_le_bytes()); // f_blocks
        buf[16..24].copy_from_slice(&500_000u64.to_le_bytes()); // f_bfree
        buf[24..32].copy_from_slice(&500_000u64.to_le_bytes()); // f_bavail
        buf[56..60].copy_from_slice(&1u32.to_le_bytes()); // f_fsid[0]
        // f_fstypename at +72 (16B): "apfs"
        buf[72..76].copy_from_slice(b"apfs");
        // f_mntonname at +88 (1024B)
        let m = mount_on.as_bytes();
        buf[88..88 + m.len().min(1023)].copy_from_slice(&m[..m.len().min(1023)]);
        // f_mntfromname at +1112 (1024B)
        buf[1112..1122].copy_from_slice(b"/dev/disk0");
        self.vm.guest_write_bytes(buf_va, &buf);
    }
}

/// Encode Darwin ARM64 `struct stat64` (144 bytes).
pub fn encode_darwin_stat64(st: &GuestStat) -> [u8; 144] {
    let mut b = [0u8; 144];
    b[0..4].copy_from_slice(&st.dev.to_le_bytes()); // st_dev
    b[4..6].copy_from_slice(&st.mode.to_le_bytes()); // st_mode
    b[6..8].copy_from_slice(&1u16.to_le_bytes()); // st_nlink
    b[8..16].copy_from_slice(&st.ino.to_le_bytes()); // st_ino
    b[16..20].copy_from_slice(&st.uid.to_le_bytes()); // st_uid
    b[20..24].copy_from_slice(&st.gid.to_le_bytes()); // st_gid
    b[24..28].copy_from_slice(&0u32.to_le_bytes()); // st_rdev
    // timestamps (atimespec, mtimespec, ctimespec, birthtimespec): 32..96
    b[96..104].copy_from_slice(&st.size.to_le_bytes()); // st_size
    let blocks = st.size.div_ceil(512);
    b[104..112].copy_from_slice(&blocks.to_le_bytes()); // st_blocks
    b[112..116].copy_from_slice(&(GUEST_PAGE_SIZE as u32).to_le_bytes()); // st_blksize
    b[116..120].copy_from_slice(&st.bsd_flags.to_le_bytes()); // st_flags
    b
}

fn sysctl_name_to_oid(name: &str) -> Option<Vec<i32>> {
    match name {
        "kern.ostype" => Some(vec![1, 1]),
        "kern.osrelease" => Some(vec![1, 2]),
        "kern.osrev" => Some(vec![1, 3]),
        "kern.version" => Some(vec![1, 4]),
        "kern.argmax" => Some(vec![1, 8]),
        "kern.hostname" => Some(vec![1, 10]),
        "kern.boottime" => Some(vec![1, 21]),
        "kern.osversion" => Some(vec![1, 65]),
        "hw.machine" => Some(vec![6, 1]),
        "hw.model" => Some(vec![6, 2]),
        "hw.ncpu" => Some(vec![6, 3]),
        "hw.pagesize" => Some(vec![6, 7]),
        "hw.memsize" => Some(vec![6, 24]),
        "hw.activecpu" => Some(vec![6, 25]),
        "hw.cachelinesize" => Some(vec![6, 108]),
        "vm.malloc_ranges" => Some(vec![99, 1]),
        "security.mac.amfi.developer_mode_status" => Some(vec![99, 2]),
        _ => None,
    }
}
