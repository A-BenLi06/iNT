//! A64 -> Windows x64 leaf functions. Arguments stay in RCX (Cpu), RDX
//! (data), R8 (guest base), R9 (limits). Only RAX/R10/R11 are scratch.
use crate::{
    Cpu, Memory,
    arm::{self, Op},
};
use iced_x86::{IcedError, code_asm::*};
use std::{ffi::c_void, mem::offset_of, ptr::NonNull};
use windows_sys::Win32::System::{
    Diagnostics::Debug::FlushInstructionCache, Memory::*, Threading::GetCurrentProcess,
};

const PC: i32 = offset_of!(Cpu, pc) as i32;
const NZCV: i32 = offset_of!(Cpu, nzcv) as i32;
const MAX_OPS: usize = 64;

#[repr(C)]
struct Limits {
    bytes: u64,
    remaining: u64,
}

pub(super) struct Block {
    code: NonNull<c_void>,
    pub len: u64,
    svc: Option<u16>,
}

impl Drop for Block {
    fn drop(&mut self) {
        // SAFETY: each Block owns one complete VirtualAlloc allocation.
        unsafe {
            VirtualFree(self.code.as_ptr(), 0, MEM_RELEASE);
        }
    }
}

impl Block {
    pub fn new(entry: u64, words: &[u32]) -> Result<Self, String> {
        let mut ops = Vec::new();
        let mut svc = None;
        for &word in words.iter().take(MAX_OPS) {
            let Some(op) = arm::decode(word) else {
                // Retire earlier instructions before reporting a decode fault.
                if ops.is_empty() {
                    return Err(crate::unsupported(entry, word));
                }
                break;
            };
            ops.push(op);
            match op {
                Op::Svc(imm) => {
                    svc = Some(imm);
                    break;
                }
                Op::Branch { .. } | Op::Cond { .. } | Op::Cbz { .. } => break,
                _ => (),
            }
        }
        let bytes = emit(entry, &ops).map_err(|err| err.to_string())?;
        // SAFETY: a fresh RW allocation becomes RX before publication. No guest
        // memory is executable. Drop releases the allocation on every error path.
        unsafe {
            let ptr = VirtualAlloc(
                std::ptr::null(),
                bytes.len(),
                MEM_COMMIT | MEM_RESERVE,
                PAGE_READWRITE,
            );
            let code =
                NonNull::new(ptr).ok_or_else(|| std::io::Error::last_os_error().to_string())?;
            let block = Self {
                code,
                len: ops.len() as u64,
                svc,
            };
            std::ptr::copy_nonoverlapping(bytes.as_ptr(), ptr.cast(), bytes.len());
            let mut old = 0;
            if VirtualProtect(ptr, bytes.len(), PAGE_EXECUTE_READ, &mut old) == 0
                || FlushInstructionCache(GetCurrentProcess(), ptr, bytes.len()) == 0
            {
                return Err(std::io::Error::last_os_error().to_string());
            }
            Ok(block)
        }
    }

    pub fn run(
        &self,
        cpu: &mut Cpu,
        mem: &mut Memory,
        budget: &mut u64,
        words: &[u32],
    ) -> Result<Option<u16>, String> {
        debug_assert!(*budget >= self.len);
        let entry = cpu.pc;
        let mut limits = Limits {
            bytes: mem.data.len() as u64,
            remaining: *budget,
        };
        type Func = unsafe extern "win64" fn(*mut Cpu, *mut u8, u64, *mut Limits) -> u32;
        // SAFETY: only emit() creates these functions. All Cpu accesses have
        // fixed displacements and each data access is checked before use.
        let status = unsafe {
            let f: Func = std::mem::transmute(self.code.as_ptr());
            f(cpu, mem.data.as_mut_ptr(), mem.base, &mut limits)
        };
        if status != 0 {
            let word = words[((cpu.pc - entry) / 4) as usize];
            if let Some(Op::Mem {
                rn,
                offset,
                size,
                load,
                ..
            }) = arm::decode(word)
            {
                let base = if rn == 31 { cpu.sp } else { cpu.x[rn as usize] };
                let addr = base.wrapping_add(u64::from(offset));
                let action = if load { "read" } else { "write" };
                return Err(format!(
                    "{action} {size} bytes at {addr:#x}, pc={:#x}",
                    cpu.pc
                ));
            }
            return Err(format!("unexpected JIT fault at pc={:#x}", cpu.pc));
        }
        *budget = limits.remaining;
        Ok(self.svc)
    }
}

// Register 31 means SP where permitted. Zero-register uses are handled explicitly.
fn slot(reg: u8) -> AsmMemoryOperand {
    let offset = if reg == 31 {
        offset_of!(Cpu, sp)
    } else {
        offset_of!(Cpu, x) + 8 * reg as usize
    };
    qword_ptr(rcx + offset as i32)
}

fn save_flags(a: &mut CodeAssembler, sub: bool) -> Result<(), IcedError> {
    // LAHF packs SF/ZF/CF in AH. ARM subtraction reports no-borrow in C.
    a.seto(r11b)?;
    a.lahf()?;
    a.movzx(eax, ah)?;
    a.movzx(r11d, r11b)?;
    a.mov(r10d, eax)?;
    a.and(eax, 0xc0)?;
    a.shl(eax, 24)?;
    a.and(r10d, 1)?;
    if sub {
        a.xor(r10d, 1)?;
    }
    a.shl(r10d, 29)?;
    a.shl(r11d, 28)?;
    a.or(eax, r10d)?;
    a.or(eax, r11d)?;
    a.mov(dword_ptr(rcx + NZCV), eax)
}

fn emit(entry: u64, ops: &[Op]) -> Result<Vec<u8>, IcedError> {
    let mut a = CodeAssembler::new(64)?;
    let mut start = a.create_label();
    let mut done = a.create_label();
    let mut fault = a.create_label();
    let mut has_memory = false;
    let mut branch = false;
    let mut loop_edge = false;
    let mut next = entry;
    a.set_label(&mut start)?;
    // The NOP also anchors the start label for empty guest NOP blocks.
    a.nop()?;
    for &op in ops {
        let pc = next;
        next += 4;
        match op {
            Op::Mov { rd, value } => {
                if rd != 31 {
                    a.mov(rax, value)?;
                    a.mov(slot(rd), rax)?;
                }
            }
            Op::Add {
                rd,
                rn,
                imm,
                sub,
                flags,
                wide,
            } => {
                a.mov(rax, slot(rn))?;
                match (wide, sub) {
                    (true, true) => a.sub(rax, imm as i32)?,
                    (true, false) => a.add(rax, imm as i32)?,
                    (false, true) => a.sub(eax, imm)?,
                    (false, false) => a.add(eax, imm)?,
                }
                if rd != 31 || !flags {
                    a.mov(slot(rd), rax)?;
                }
                if flags {
                    save_flags(&mut a, sub)?;
                }
            }
            Op::Mem {
                rt,
                rn,
                offset,
                size,
                load,
            } => {
                has_memory = true;
                a.mov(r11, pc)?;
                a.mov(rax, slot(rn))?;
                a.add(rax, offset as i32)?;
                a.sub(rax, r8)?;
                // Check offset <= len - size, including len < size and VA underflow.
                a.mov(r10, qword_ptr(r9))?;
                a.sub(r10, i32::from(size))?;
                a.jb(fault)?;
                a.cmp(rax, r10)?;
                a.ja(fault)?;
                let addr = rdx + rax;
                if load {
                    match size {
                        1 => a.movzx(r10d, byte_ptr(addr))?,
                        2 => a.movzx(r10d, word_ptr(addr))?,
                        4 => a.mov(r10d, dword_ptr(addr))?,
                        8 => a.mov(r10, qword_ptr(addr))?,
                        _ => unreachable!(),
                    }
                    if rt != 31 {
                        a.mov(slot(rt), r10)?;
                    }
                } else {
                    if rt == 31 {
                        a.xor(r10d, r10d)?;
                    } else {
                        a.mov(r10, slot(rt))?;
                    }
                    match size {
                        1 => a.mov(byte_ptr(addr), r10b)?,
                        2 => a.mov(word_ptr(addr), r10w)?,
                        4 => a.mov(dword_ptr(addr), r10d)?,
                        8 => a.mov(qword_ptr(addr), r10)?,
                        _ => unreachable!(),
                    }
                }
            }
            Op::Branch { delta } => {
                next = pc.wrapping_add_signed(delta);
                loop_edge = next == entry;
            }
            Op::Cbz { delta, .. } | Op::Cond { delta, .. } => {
                branch = true;
                let target = pc.wrapping_add_signed(delta);
                loop_edge = target == entry;
                let take_if_zero = match op {
                    Op::Cbz {
                        rt, nonzero, wide, ..
                    } => {
                        if rt == 31 {
                            a.xor(eax, eax)?;
                        } else {
                            a.mov(rax, slot(rt))?;
                        }
                        if wide {
                            a.test(rax, rax)?;
                        } else {
                            a.test(eax, eax)?;
                        }
                        !nonzero
                    }
                    Op::Cond { cond, .. } => {
                        a.test(dword_ptr(rcx + NZCV), 1 << 30)?;
                        cond == 1
                    }
                    _ => unreachable!(),
                };
                a.mov(rax, next)?;
                a.mov(r10, target)?;
                if take_if_zero {
                    a.cmovz(rax, r10)?;
                } else {
                    a.cmovnz(rax, r10)?;
                }
            }
            Op::Svc(_) | Op::Nop => (),
        }
    }
    if !branch {
        a.mov(rax, next)?;
    }
    let remaining = qword_ptr(r9 + offset_of!(Limits, remaining) as i32);
    a.sub(remaining, ops.len() as i32)?;
    if loop_edge {
        // Link a self-loop inside this function without skipping timeslice checks.
        a.mov(r10, entry)?;
        a.cmp(rax, r10)?;
        a.jne(done)?;
        a.cmp(remaining, ops.len() as i32)?;
        a.jae(start)?;
        a.set_label(&mut done)?;
    }
    a.mov(qword_ptr(rcx + PC), rax)?;
    a.xor(eax, eax)?;
    a.ret()?;
    if has_memory {
        a.set_label(&mut fault)?;
        a.mov(qword_ptr(rcx + PC), r11)?;
        a.mov(eax, 1)?;
        a.ret()?;
    }
    a.assemble(0)
}
