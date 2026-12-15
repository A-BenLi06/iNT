//! A64 integer subset shared by the decoder, reference interpreter and JIT.

use crate::{Cpu, Memory};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Op {
    Mov {
        rd: u8,
        value: u64,
    },
    Add {
        rd: u8,
        rn: u8,
        imm: u32,
        sub: bool,
        flags: bool,
        wide: bool,
    },
    Mem {
        rt: u8,
        rn: u8,
        offset: u32,
        size: u8,
        load: bool,
    },
    Branch {
        delta: i64,
    },
    Cbz {
        rt: u8,
        delta: i64,
        nonzero: bool,
        wide: bool,
    },
    Cond {
        delta: i64,
        cond: u8,
    },
    Svc(u16),
    Nop,
}

/// Branch offsets are signed byte displacements from the branch itself.
fn displacement(field: u32, bits: u32) -> i64 {
    i64::from(((field << (32 - bits)) as i32) >> (32 - bits)) * 4
}

pub fn decode(word: u32) -> Option<Op> {
    let rd = (word & 31) as u8;
    let rn = ((word >> 5) & 31) as u8;
    let wide = word >> 31 != 0;
    let imm12 = (word >> 10) & 0xfff;
    let bit22 = word & (1 << 22) != 0;

    if word & 0x7f80_0000 == 0x5280_0000 {
        let shift = ((word >> 21) & 3) * 16;
        if !wide && shift >= 32 {
            return None;
        }
        Some(Op::Mov {
            rd,
            value: u64::from((word >> 5) & 0xffff) << shift,
        })
    } else if word & 0x1f80_0000 == 0x1100_0000 {
        Some(Op::Add {
            rd,
            rn,
            imm: if bit22 { imm12 << 12 } else { imm12 },
            sub: word & (1 << 30) != 0,
            flags: word & (1 << 29) != 0,
            wide,
        })
    } else if word & 0x3f80_0000 == 0x3900_0000 {
        let scale = word >> 30;
        Some(Op::Mem {
            rt: rd,
            rn,
            offset: imm12 << scale,
            size: 1 << scale,
            load: bit22,
        })
    } else if word & 0xfc00_0000 == 0x1400_0000 {
        Some(Op::Branch {
            delta: displacement(word, 26),
        })
    } else if word & 0x7e00_0000 == 0x3400_0000 {
        Some(Op::Cbz {
            rt: rd,
            delta: displacement(word >> 5, 19),
            nonzero: word & (1 << 24) != 0,
            wide,
        })
    } else if word & 0xff00_001e == 0x5400_0000 {
        Some(Op::Cond {
            delta: displacement(word >> 5, 19),
            cond: (word & 1) as u8,
        })
    } else if word & 0xffe0_001f == 0xd400_0001 {
        Some(Op::Svc((word >> 5) as u16))
    } else if word == 0xd503_201f {
        Some(Op::Nop)
    } else {
        None
    }
}

// Register 31 names SP for base addresses and non-flag-setting ADD/SUB
// destinations, but the zero register for data operands.
fn read_reg(cpu: &Cpu, reg: u8, reg31: u64) -> u64 {
    if reg == 31 {
        reg31
    } else {
        cpu.x[reg as usize]
    }
}

fn write_reg(cpu: &mut Cpu, reg: u8, value: u64) {
    if reg != 31 {
        cpu.x[reg as usize] = value;
    }
}

fn width_mask(wide: bool) -> u64 {
    if wide { u64::MAX } else { u32::MAX.into() }
}

/// Execute one decoded instruction. Faults leave PC at the failing instruction.
pub fn step(cpu: &mut Cpu, mem: &mut Memory, op: Op) -> Result<Option<u16>, String> {
    let mut next = cpu.pc.wrapping_add(4);
    let mut svc = None;
    match op {
        Op::Mov { rd, value } => write_reg(cpu, rd, value),
        Op::Add {
            rd,
            rn,
            imm,
            sub,
            flags,
            wide,
        } => {
            let mask = width_mask(wide);
            let a = read_reg(cpu, rn, cpu.sp) & mask;
            let b = u64::from(imm);
            let value = if sub {
                a.wrapping_sub(b)
            } else {
                a.wrapping_add(b)
            } & mask;
            if flags {
                let sign = 1u64 << if wide { 63 } else { 31 };
                let n = value & sign != 0;
                let z = value == 0;
                let c = if sub { a >= b } else { value < a };
                let v = ((a ^ value) & (if sub { a ^ b } else { !(a ^ b) }) & sign) != 0;
                cpu.nzcv =
                    (n as u32) << 31 | (z as u32) << 30 | (c as u32) << 29 | (v as u32) << 28;
            }
            if rd == 31 && !flags {
                cpu.sp = value;
            } else {
                write_reg(cpu, rd, value);
            }
        }
        Op::Mem {
            rt,
            rn,
            offset,
            size,
            load,
        } => {
            let addr = read_reg(cpu, rn, cpu.sp).wrapping_add(u64::from(offset));
            let len = usize::from(size);
            if load {
                let bytes = mem
                    .read(addr, len)
                    .ok_or_else(|| format!("read {len} bytes at {addr:#x}, pc={:#x}", cpu.pc))?;
                let mut value = [0; 8];
                value[..len].copy_from_slice(bytes);
                write_reg(cpu, rt, u64::from_le_bytes(value));
            } else {
                let bytes = read_reg(cpu, rt, 0).to_le_bytes();
                if !mem.write(addr, &bytes[..len]) {
                    return Err(format!("write {len} bytes at {addr:#x}, pc={:#x}", cpu.pc));
                }
            }
        }
        Op::Branch { delta } => next = cpu.pc.wrapping_add_signed(delta),
        Op::Cbz {
            rt,
            delta,
            nonzero,
            wide,
        } => {
            if (read_reg(cpu, rt, 0) & width_mask(wide) != 0) == nonzero {
                next = cpu.pc.wrapping_add_signed(delta);
            }
        }
        Op::Cond { delta, cond } => {
            let z = cpu.nzcv & (1 << 30) != 0;
            if z == (cond == 0) {
                next = cpu.pc.wrapping_add_signed(delta);
            }
        }
        Op::Svc(imm) => svc = Some(imm),
        Op::Nop => {}
    }
    cpu.pc = next;
    Ok(svc)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn run(cpu: &mut Cpu, mem: &mut Memory, word: u32) -> Option<u16> {
        step(cpu, mem, decode(word).unwrap()).unwrap()
    }

    #[test]
    fn rejects_unimplemented_or_reserved_encodings() {
        for word in [
            0x52c0_0000, // MOVZ W with an out-of-range shift
            0x9180_0000, // ADDG
            0xb980_0000, // LDRSW
            0x3d40_0000, // SIMD LDR
            0x9400_0000, // BL
            0x5400_0002, // B.CS
            0x5400_0010, // BC.EQ
            0xd400_0002, // HVC
        ] {
            assert_eq!(decode(word), None, "{word:#x}");
        }
    }

    #[test]
    fn movz_and_svc_preserve_immediates() {
        let mut cpu = Cpu::default();
        let mut mem = Memory::new(0, 64);
        run(&mut cpu, &mut mem, 0xd2ff_ffe0); // MOVZ X0, #65535, LSL #48
        assert_eq!(cpu.x[0], 0xffff_0000_0000_0000);
        run(&mut cpu, &mut mem, 0x52bf_ffe0); // MOVZ W0, #65535, LSL #16
        assert_eq!(cpu.x[0], 0xffff_0000);
        assert_eq!(run(&mut cpu, &mut mem, 0xd503_201f), None);
        assert_eq!(run(&mut cpu, &mut mem, 0xd41f_ffe1), Some(0xffff));
        assert_eq!(cpu.pc, 16);
    }

    #[test]
    fn arithmetic_sets_nzcv_at_operand_width() {
        let mut cpu = Cpu::default();
        let mut mem = Memory::new(0, 64);
        for (word, input, result, flags) in [
            (0x3100_0400, u64::MAX, 0, 0x6000_0000), // ADDS W0, W0, #1
            (0x3100_0400, 0x7fff_ffff, 0x8000_0000, 0x9000_0000),
            (0xb100_0400, u64::MAX, 0, 0x6000_0000),
            (0xf100_0400, 0, u64::MAX, 0x8000_0000), // SUBS X0, X0, #1
            (0xf100_0400, 1, 0, 0x6000_0000),
            (0xf100_0400, 1 << 63, i64::MAX as u64, 0x3000_0000),
        ] {
            cpu.x[0] = input;
            run(&mut cpu, &mut mem, word);
            assert_eq!((cpu.x[0], cpu.nzcv), (result, flags));
        }
    }

    #[test]
    fn register_31_switches_between_sp_and_zero() {
        let mut cpu = Cpu::default();
        let mut mem = Memory::new(0x1000, 64);
        run(&mut cpu, &mut mem, 0x9140_07ff); // ADD SP, SP, #1, LSL #12
        assert_eq!(cpu.sp, 0x1000);
        run(&mut cpu, &mut mem, 0xf100_07ff); // CMP SP, #1
        assert_eq!(cpu.nzcv, 0x2000_0000);
        assert_eq!(cpu.sp, 0x1000);
        assert!(mem.write(0x1000, &[0xff; 8]));
        run(&mut cpu, &mut mem, 0xf900_03ff); // STR XZR, [SP]
        assert_eq!(mem.read(0x1000, 8).unwrap(), &[0; 8]);
        run(&mut cpu, &mut mem, 0xd100_07ff); // SUB SP, SP, #1
        assert_eq!((cpu.sp, cpu.nzcv), (0xfff, 0x2000_0000));
    }

    #[test]
    fn branches_use_current_pc_and_respect_width() {
        let mut cpu = Cpu {
            pc: 0x100,
            ..Cpu::default()
        };
        let mut mem = Memory::new(0, 64);
        cpu.x[0] = 1 << 32;
        run(&mut cpu, &mut mem, 0x17ff_ffff); // B -4
        assert_eq!(cpu.pc, 0xfc);
        run(&mut cpu, &mut mem, 0x3400_0040); // CBZ W0, +8
        assert_eq!(cpu.pc, 0x104);
        run(&mut cpu, &mut mem, 0xb5ff_ffc0); // CBNZ X0, -8
        assert_eq!(cpu.pc, 0xfc);
        run(&mut cpu, &mut mem, 0x5400_0040); // B.EQ +8
        assert_eq!(cpu.pc, 0x100);
        run(&mut cpu, &mut mem, 0x54ff_ffc1); // B.NE -8
        assert_eq!(cpu.pc, 0xf8);
    }

    #[test]
    fn unsigned_memory_offsets_are_scaled_and_loads_zero_extend() {
        let mut cpu = Cpu::default();
        let mut mem = Memory::new(0x1000, 64);
        cpu.x[1] = 0x1000;
        let input = 0xfedc_ba98_7654_32ff_u64;
        for (word, size) in [
            (0x3900_0420, 1),
            (0x7900_0420, 2),
            (0xb900_0420, 4),
            (0xf900_0420, 8),
        ] {
            cpu.x[0] = input;
            run(&mut cpu, &mut mem, word);
            let bytes = mem.read(0x1000 + size as u64, size).unwrap();
            assert_eq!(bytes, &input.to_le_bytes()[..size]);
            cpu.x[0] = u64::MAX;
            run(&mut cpu, &mut mem, word | (1 << 22));
            assert_eq!(cpu.x[0], input & (u64::MAX >> (64 - size * 8)));
        }
    }

    #[test]
    fn memory_fault_does_not_advance_or_partially_commit() {
        let mut cpu = Cpu::default();
        let mut mem = Memory::new(0x1000, 64);
        cpu.x[1] = 0x103c;
        cpu.x[0] = u64::MAX;
        for word in [0xf900_0020, 0xf940_0020, 0xf940_003f] {
            assert!(step(&mut cpu, &mut mem, decode(word).unwrap()).is_err());
            assert_eq!((cpu.pc, cpu.x[0]), (0, u64::MAX));
            assert_eq!(mem.read(0x103c, 4).unwrap(), &[0; 4]);
        }
    }
}
