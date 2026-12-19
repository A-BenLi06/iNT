use std::fs::{self, File};
use std::io::Write;
use std::path::Path;

use crate::error::{FwprepError, Result};

pub const CACHE_PATCHES_MAGIC: &[u8; 8] = b"WSMPCH01";
pub const CACHE_PATCHES_VERSION: u32 = 1;

pub const A64_NOP: u32 = 0xD503_201F;
pub const A64_RET_X30: u32 = 0xD65F_03C0;

/// Reserved `SVC` immediate ranges (Phase 1 -> Phase 2 executor contract):
/// - `0x4000..=0x401F`: `MRS Xt, TPIDRRO_EL0`
/// - `0x4020..=0x403F`: `MRS Xt, TPIDR_EL0`
/// - `0x4040..=0x405F`: `MSR TPIDR_EL0, Xt`
/// - `0x4060`: out-of-range `LDRAA/LDRAB Xt, [Xn, #simm10]!` (looked up in `cache_patches.bin`)
pub const SVC_IMM_MRS_TPIDRRO_BASE: u16 = 0x4000;
pub const SVC_IMM_MRS_TPIDR_BASE: u16 = 0x4020;
pub const SVC_IMM_MSR_TPIDR_BASE: u16 = 0x4040;
pub const SVC_IMM_LDRAA_FALLBACK: u16 = 0x4060;

#[inline]
pub const fn encode_svc(imm16: u16) -> u32 {
    0xD400_0001 | ((imm16 as u32) << 5)
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u8)]
pub enum PatchKind {
    PacSignOrAuthToNop = 1,
    XpaciXpacdToAnd = 2,
    PacgaToMovzZero = 3,
    BraaBrabToBr = 4,
    BlraaBlrabToBlr = 5,
    RetaaRetabToRet = 6,
    LdraaLdrabToLdr = 7,
    LdraaLdrabToSvcFallback = 8,
    MrsTpidrroToSvc = 9,
    MrsTpidrToSvc = 10,
    MsrTpidrToSvc = 11,
}

impl PatchKind {
    pub fn from_u8(v: u8) -> Option<Self> {
        match v {
            1 => Some(Self::PacSignOrAuthToNop),
            2 => Some(Self::XpaciXpacdToAnd),
            3 => Some(Self::PacgaToMovzZero),
            4 => Some(Self::BraaBrabToBr),
            5 => Some(Self::BlraaBlrabToBlr),
            6 => Some(Self::RetaaRetabToRet),
            7 => Some(Self::LdraaLdrabToLdr),
            8 => Some(Self::LdraaLdrabToSvcFallback),
            9 => Some(Self::MrsTpidrroToSvc),
            10 => Some(Self::MrsTpidrToSvc),
            11 => Some(Self::MsrTpidrToSvc),
            _ => None,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct InstructionPatch {
    pub vm_addr: u64,
    pub original_insn: u32,
    pub patched_insn: u32,
    pub kind: PatchKind,
}

#[derive(Debug, Clone, Default)]
pub struct RewriteStats {
    pub instructions_scanned: u64,
    pub pac_rewritten: u64,
    pub tls_rewritten: u64,
    pub ldraa_fallback_svcs: u64,
}

/// Inspect a single 32-bit AArch64/arm64e instruction word and return its 4-byte static rewrite
/// if it is a PAC or EL0 TLS system-register instruction.
pub fn rewrite_arm64e_instruction(insn: u32) -> Option<(u32, PatchKind)> {
    // 1. EL0 TLS system register reads/writes
    // MRS Xt, TPIDRRO_EL0: 0xD53B_D060 | rt
    if (insn & 0xFFFF_FFE0) == 0xD53B_D060 {
        let rt = (insn & 0x1F) as u16;
        return Some((
            encode_svc(SVC_IMM_MRS_TPIDRRO_BASE | rt),
            PatchKind::MrsTpidrroToSvc,
        ));
    }
    // MRS Xt, TPIDR_EL0: 0xD53B_D040 | rt
    if (insn & 0xFFFF_FFE0) == 0xD53B_D040 {
        let rt = (insn & 0x1F) as u16;
        return Some((
            encode_svc(SVC_IMM_MRS_TPIDR_BASE | rt),
            PatchKind::MrsTpidrToSvc,
        ));
    }
    // MSR TPIDR_EL0, Xt: 0xD51B_D040 | rt
    if (insn & 0xFFFF_FFE0) == 0xD51B_D040 {
        let rt = (insn & 0x1F) as u16;
        return Some((
            encode_svc(SVC_IMM_MSR_TPIDR_BASE | rt),
            PatchKind::MsrTpidrToSvc,
        ));
    }

    // 2. Hint-space PAuth instructions (0xD503_201F | (CRm << 8) | (op2 << 5))
    // XPACLRI = 0xD503_20FF -> AND X30, X30, #0x0000_FFFF_FFFF_FFFF
    if insn == 0xD503_20FF {
        return Some((encode_and_strip_top16(30), PatchKind::XpaciXpacdToAnd));
    }
    // PACIA1716 (0xD503_211F), PACIB1716 (0xD503_215F), AUTIA1716 (0xD503_219F), AUTIB1716 (0xD503_21DF),
    // PACIAZ (0xD503_231F), PACIASP (0xD503_233F), PACIBZ (0xD503_235F), PACIBSP (0xD503_237F),
    // AUTIAZ (0xD503_239F), AUTIASP (0xD503_23BF), AUTIBZ (0xD503_23DF), AUTIBSP (0xD503_23FF)
    if matches!(
        insn,
        0xD503_211F
            | 0xD503_215F
            | 0xD503_219F
            | 0xD503_21DF
            | 0xD503_231F
            | 0xD503_233F
            | 0xD503_235F
            | 0xD503_237F
            | 0xD503_239F
            | 0xD503_23BF
            | 0xD503_23DF
            | 0xD503_23FF
    ) {
        return Some((A64_NOP, PatchKind::PacSignOrAuthToNop));
    }

    // 3. Data-processing (1 source) PAuth instructions: 1 1 0 1 1 0 1 0 1 1 0 0 0 0 0 1 0 0 Z op[2:0] Rn Rd
    // Top 18 bits: 0xDAC1_0000 .. 0xDAC1_4FFF (bits [31:14] == 0b110110101100000100 == 0x36B04)
    if (insn & 0xFFFF_C000) == 0xDAC1_0000 {
        let z = (insn >> 13) & 1;
        let op = (insn >> 10) & 0x7;
        let rn = (insn >> 5) & 0x1F;
        let rd = insn & 0x1F;
        // XPACI (0xDAC1_43E0 | rd): Z=0, op=0 (with bit 14=1? Wait: XPACI is 1101101011000001 010000 11111 Rd = 0xDAC1_43E0)
        // Here bits [31:14] == 0xDAC1_0000 covers Z=0/1, op=0..7: PACIA/B, PACDA/B, AUTIA/B, AUTDA/B, PACIZA/B, PACDZA/B, AUTIZA/B, AUTDZA/B
        let _ = (z, op, rn, rd);
        return Some((A64_NOP, PatchKind::PacSignOrAuthToNop));
    }
    // XPACI Xd (0xDAC1_43E0 | rd) and XPACD Xd (0xDAC1_47E0 | rd)
    if (insn & 0xFFFF_FBE0) == 0xDAC1_43E0 {
        let rd = insn & 0x1F;
        return Some((encode_and_strip_top16(rd), PatchKind::XpaciXpacdToAnd));
    }

    // 4. PACGA Xd, Xn, Xm: 1001_1010_110_Rm_001100_Rn_Rd (mask 0xFFE0_FC00 == 0x9AC0_3000)
    if (insn & 0xFFE0_FC00) == 0x9AC0_3000 {
        let rd = insn & 0x1F;
        // MOVZ Xd, #0 -> 0xD280_0000 | rd
        return Some((0xD280_0000 | rd, PatchKind::PacgaToMovzZero));
    }

    // 5. Authenticated indirect branches & returns
    // RETAA (0xD65F_0BFF), RETAB (0xD65F_0FFF) -> RET (0xD65F_03C0)
    if insn == 0xD65F_0BFF || insn == 0xD65F_0FFF {
        return Some((A64_RET_X30, PatchKind::RetaaRetabToRet));
    }
    // BRAAZ Xn (0xD61F_081F | rn<<5), BRABZ Xn (0xD61F_0C1F | rn<<5)
    if (insn & 0xFFFF_F81F) == 0xD61F_081F {
        let rn = (insn >> 5) & 0x1F;
        return Some((0xD61F_0000 | (rn << 5), PatchKind::BraaBrabToBr));
    }
    // BRAA Xn, Xm (0xD71F_0800 | rn<<5 | rm), BRAB Xn, Xm (0xD71F_0C00 | rn<<5 | rm)
    if (insn & 0xFFFF_F800) == 0xD71F_0800 {
        let rn = (insn >> 5) & 0x1F;
        return Some((0xD61F_0000 | (rn << 5), PatchKind::BraaBrabToBr));
    }
    // BLRAAZ Xn (0xD63F_081F | rn<<5), BLRABZ Xn (0xD63F_0C1F | rn<<5)
    if (insn & 0xFFFF_F81F) == 0xD63F_081F {
        let rn = (insn >> 5) & 0x1F;
        return Some((0xD63F_0000 | (rn << 5), PatchKind::BlraaBlrabToBlr));
    }
    // BLRAA Xn, Xm (0xD73F_0800 | rn<<5 | rm), BLRAB Xn, Xm (0xD73F_0C00 | rn<<5 | rm)
    if (insn & 0xFFFF_F800) == 0xD73F_0800 {
        let rn = (insn >> 5) & 0x1F;
        return Some((0xD63F_0000 | (rn << 5), PatchKind::BlraaBlrabToBlr));
    }

    // 6. LDRAA / LDRAB Xt, [Xn, #simm10]{!}
    // Encoding: 1111_1000_0 M(23) S(22) 1 imm9(20:12) W(11) 1 Rn(9:5) Rt(4:0)
    // Mask: 0xFF20_0400 == 0xF820_0400 (bits 31:24 = 0xF8, bit 21 = 1, bit 10 = 1)
    if (insn & 0xFF20_0400) == 0xF820_0400 {
        let s_bit = (insn >> 22) & 1;
        let imm9 = (insn >> 12) & 0x1FF;
        let w_bit = (insn >> 11) & 1;
        let rn = (insn >> 5) & 0x1F;
        let rt = insn & 0x1F;

        // 10-bit signed integer scaled by 8: range [-4096, +4088]
        let simm10_raw = ((s_bit << 9) | imm9) as i32;
        let simm10 = if (simm10_raw & 0x200) != 0 {
            simm10_raw | !0x3FF
        } else {
            simm10_raw
        };
        let byte_offset = simm10 * 8;

        if w_bit == 0 && byte_offset >= 0 {
            // Non-writeback non-negative multiple of 8 -> LDR Xt, [Xn, #uimm12*8]
            // Encoding: 0xF940_0000 | (imm12 << 10) | (rn << 5) | rt
            let imm12 = (byte_offset / 8) as u32;
            let ldr = 0xF940_0000 | ((imm12 & 0xFFF) << 10) | (rn << 5) | rt;
            return Some((ldr, PatchKind::LdraaLdrabToLdr));
        } else if (-256..=255).contains(&byte_offset) {
            let imm9_u = (byte_offset as u32) & 0x1FF;
            if w_bit == 0 {
                // LDUR Xt, [Xn, #simm9]: 0xF840_0000 | (imm9 << 12) | (rn << 5) | rt
                let ldur = 0xF840_0000 | (imm9_u << 12) | (rn << 5) | rt;
                return Some((ldur, PatchKind::LdraaLdrabToLdr));
            } else if rn != rt && rn != 31 {
                // LDR Xt, [Xn, #simm9]!: 0xF840_0C00 | (imm9 << 12) | (rn << 5) | rt
                // (Skip direct rewrite if rn == rt since pre-index writeback with rn==rt is UNPREDICTABLE)
                let ldr_pre = 0xF840_0C00 | (imm9_u << 12) | (rn << 5) | rt;
                return Some((ldr_pre, PatchKind::LdraaLdrabToLdr));
            } else {
                return Some((
                    encode_svc(SVC_IMM_LDRAA_FALLBACK),
                    PatchKind::LdraaLdrabToSvcFallback,
                ));
            }
        } else {
            // Out of 9-bit signed range (e.g. negative offset < -256 or pre-index >= 256):
            // Emit SVC #0x4060 and record exact original instruction in cache_patches.bin.
            return Some((
                encode_svc(SVC_IMM_LDRAA_FALLBACK),
                PatchKind::LdraaLdrabToSvcFallback,
            ));
        }
    }

    None
}

/// Encode `AND Xd, Xd, #0x0000_FFFF_FFFF_FFFF` (64-bit logical immediate: N=1, immr=0, imms=47).
#[inline]
pub const fn encode_and_strip_top16(rd: u32) -> u32 {
    // AND (immediate) 64-bit: sf=1, opc=00, 100100, N=1, immr=0 (6 bits), imms=47 (0b101111, 6 bits), Rn=rd, Rd=rd
    0x9240_BC00 | ((rd & 0x1F) << 5) | (rd & 0x1F)
}

/// Scan a slice of executable AArch64 instructions in-place, applying all PAC and TLS rewrites.
pub fn rewrite_code_slice(
    code: &mut [u8],
    base_vm_addr: u64,
    patches: &mut Vec<InstructionPatch>,
    stats: &mut RewriteStats,
) {
    let aligned_len = code.len() & !3;
    for off in (0..aligned_len).step_by(4) {
        stats.instructions_scanned += 1;
        let orig = u32::from_le_bytes(code[off..off + 4].try_into().unwrap());
        if let Some((patched, kind)) = rewrite_arm64e_instruction(orig) {
            code[off..off + 4].copy_from_slice(&patched.to_le_bytes());
            match kind {
                PatchKind::MrsTpidrroToSvc
                | PatchKind::MrsTpidrToSvc
                | PatchKind::MsrTpidrToSvc => {
                    stats.tls_rewritten += 1;
                }
                PatchKind::LdraaLdrabToSvcFallback => {
                    stats.pac_rewritten += 1;
                    stats.ldraa_fallback_svcs += 1;
                }
                _ => {
                    stats.pac_rewritten += 1;
                }
            }
            patches.push(InstructionPatch {
                vm_addr: base_vm_addr + off as u64,
                original_insn: orig,
                patched_insn: patched,
                kind,
            });
        }
    }
}

/// Code section span inside a Mach-O image (identified by `S_ATTR_PURE_INSTRUCTIONS` or `S_ATTR_SOME_INSTRUCTIONS`).
#[derive(Debug, Clone, Copy)]
pub struct MachoCodeSection {
    pub vm_addr: u64,
    pub file_offset: u64,
    pub size: u64,
}

const MH_MAGIC_64: u32 = 0xFEED_FACF;
const FAT_MAGIC: u32 = 0xCAFE_BABE;
const FAT_CIGAM: u32 = 0xBEBA_FECA;
const CPU_TYPE_ARM64: u32 = 0x0100_000C;
const LC_SEGMENT_64: u32 = 0x19;
const S_ATTR_PURE_INSTRUCTIONS: u32 = 0x8000_0000;
const S_ATTR_SOME_INSTRUCTIONS: u32 = 0x0000_0400;

/// Parse a 64-bit Mach-O header in `image_bytes` and return all executable code sections
/// (`S_ATTR_PURE_INSTRUCTIONS` | `S_ATTR_SOME_INSTRUCTIONS`).
pub fn find_macho64_code_sections(image_bytes: &[u8]) -> Result<Vec<MachoCodeSection>> {
    if image_bytes.len() < 32 {
        return Err(FwprepError::invalid(
            "macho",
            "buffer shorter than mach_header_64",
        ));
    }
    let magic = u32::from_le_bytes(image_bytes[0..4].try_into().unwrap());
    if magic != MH_MAGIC_64 {
        return Err(FwprepError::invalid(
            "macho",
            format!("unexpected Mach-O magic 0x{magic:08x}"),
        ));
    }
    let ncmds = u32::from_le_bytes(image_bytes[16..20].try_into().unwrap()) as usize;
    let sizeofcmds = u32::from_le_bytes(image_bytes[20..24].try_into().unwrap()) as usize;
    let mut pos = 32usize;
    let end = (32 + sizeofcmds).min(image_bytes.len());

    let mut sections = Vec::new();
    for _ in 0..ncmds {
        if pos + 8 > end {
            break;
        }
        let cmd = u32::from_le_bytes(image_bytes[pos..pos + 4].try_into().unwrap());
        let cmdsize =
            u32::from_le_bytes(image_bytes[pos + 4..pos + 8].try_into().unwrap()) as usize;
        if cmdsize < 8 || pos + cmdsize > end {
            break;
        }
        if cmd == LC_SEGMENT_64 && cmdsize >= 72 {
            let nsects =
                u32::from_le_bytes(image_bytes[pos + 64..pos + 68].try_into().unwrap()) as usize;
            let mut s_pos = pos + 72;
            for _ in 0..nsects {
                if s_pos + 80 > pos + cmdsize {
                    break;
                }
                let addr =
                    u64::from_le_bytes(image_bytes[s_pos + 32..s_pos + 40].try_into().unwrap());
                let size =
                    u64::from_le_bytes(image_bytes[s_pos + 40..s_pos + 48].try_into().unwrap());
                let offset =
                    u32::from_le_bytes(image_bytes[s_pos + 48..s_pos + 52].try_into().unwrap())
                        as u64;
                let flags =
                    u32::from_le_bytes(image_bytes[s_pos + 64..s_pos + 68].try_into().unwrap());
                if (flags & (S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS)) != 0 && size > 0
                {
                    sections.push(MachoCodeSection {
                        vm_addr: addr,
                        file_offset: offset,
                        size,
                    });
                }
                s_pos += 80;
            }
        }
        pos += cmdsize;
    }

    Ok(sections)
}

/// Rewrite arm64e PAC & TLS instructions in a standalone Mach-O binary (thin arm64/arm64e or Fat/Universal).
/// Strictly skips non-code sections (data, const, symbol tables).
pub fn rewrite_standalone_macho_bytes(
    bytes: &mut [u8],
) -> Result<(Vec<InstructionPatch>, RewriteStats)> {
    let mut patches = Vec::new();
    let mut stats = RewriteStats::default();
    if bytes.len() < 32 {
        return Ok((patches, stats));
    }

    let magic_le = u32::from_le_bytes(bytes[0..4].try_into().unwrap());
    if magic_le == MH_MAGIC_64 {
        let slices = vec![(0usize, bytes.len())];
        for (start, len) in slices {
            let sections = find_macho64_code_sections(&bytes[start..start + len])?;
            for sec in sections {
                let off = start + sec.file_offset as usize;
                let end = off + sec.size as usize;
                if end <= bytes.len() {
                    rewrite_code_slice(&mut bytes[off..end], sec.vm_addr, &mut patches, &mut stats);
                }
            }
        }
    } else if magic_le == FAT_CIGAM || magic_le == FAT_MAGIC {
        let nfat = u32::from_be_bytes(bytes[4..8].try_into().unwrap()) as usize;
        for i in 0..nfat {
            let off = 8 + i * 20;
            if off + 20 > bytes.len() {
                break;
            }
            let cputype = u32::from_be_bytes(bytes[off..off + 4].try_into().unwrap());
            let slice_off =
                u32::from_be_bytes(bytes[off + 8..off + 12].try_into().unwrap()) as usize;
            let slice_size =
                u32::from_be_bytes(bytes[off + 12..off + 16].try_into().unwrap()) as usize;
            if cputype == CPU_TYPE_ARM64 && slice_off + slice_size <= bytes.len() {
                let sections =
                    find_macho64_code_sections(&bytes[slice_off..slice_off + slice_size])?;
                for sec in sections {
                    let s_off = slice_off + sec.file_offset as usize;
                    let s_end = s_off + sec.size as usize;
                    if s_end <= slice_off + slice_size {
                        rewrite_code_slice(
                            &mut bytes[s_off..s_end],
                            sec.vm_addr,
                            &mut patches,
                            &mut stats,
                        );
                    }
                }
            }
        }
    }

    Ok((patches, stats))
}

/// Rewrite a standalone Mach-O file on disk in place (e.g. `rootfs/usr/lib/dyld`, `rootfs/sbin/launchd`).
pub fn rewrite_standalone_macho_file(
    path: impl AsRef<Path>,
) -> Result<(Vec<InstructionPatch>, RewriteStats)> {
    let mut data = fs::read(path.as_ref())?;
    let (patches, stats) = rewrite_standalone_macho_bytes(&mut data)?;
    if !patches.is_empty() {
        fs::write(path.as_ref(), &data)?;
    }
    Ok((patches, stats))
}

/// Serialize `InstructionPatch` records to `cache_patches.bin` (`WSMPCH01`).
pub fn write_cache_patches(path: impl AsRef<Path>, patches: &[InstructionPatch]) -> Result<()> {
    let mut sorted = patches.to_vec();
    sorted.sort_by_key(|p| p.vm_addr);

    if let Some(parent) = path.as_ref().parent() {
        fs::create_dir_all(parent)?;
    }
    let mut out = Vec::with_capacity(16 + sorted.len() * 20);
    out.extend_from_slice(CACHE_PATCHES_MAGIC);
    out.extend_from_slice(&CACHE_PATCHES_VERSION.to_le_bytes());
    out.extend_from_slice(&(sorted.len() as u32).to_le_bytes());
    for p in &sorted {
        out.extend_from_slice(&p.vm_addr.to_le_bytes());
        out.extend_from_slice(&p.original_insn.to_le_bytes());
        out.extend_from_slice(&p.patched_insn.to_le_bytes());
        out.push(p.kind as u8);
        out.extend_from_slice(&[0u8; 3]); // alignment
    }
    let mut f = File::create(path)?;
    f.write_all(&out)?;
    f.flush()?;
    Ok(())
}

/// Read `cache_patches.bin` back for verification or Phase 2 runtime fallback lookup.
pub fn read_cache_patches(path: impl AsRef<Path>) -> Result<Vec<InstructionPatch>> {
    let data = fs::read(path)?;
    if data.len() < 16 || &data[0..8] != CACHE_PATCHES_MAGIC {
        return Err(FwprepError::invalid(
            "cache_patches",
            "missing WSMPCH01 magic",
        ));
    }
    let version = u32::from_le_bytes(data[8..12].try_into().unwrap());
    if version != CACHE_PATCHES_VERSION {
        return Err(FwprepError::unsupported(
            "cache_patches",
            format!("unsupported cache_patches version {version}"),
        ));
    }
    let count = u32::from_le_bytes(data[12..16].try_into().unwrap()) as usize;
    if 16 + count * 20 > data.len() {
        return Err(FwprepError::invalid(
            "cache_patches",
            "truncated patch table",
        ));
    }
    let mut out = Vec::with_capacity(count);
    for i in 0..count {
        let off = 16 + i * 20;
        let vm_addr = u64::from_le_bytes(data[off..off + 8].try_into().unwrap());
        let original_insn = u32::from_le_bytes(data[off + 8..off + 12].try_into().unwrap());
        let patched_insn = u32::from_le_bytes(data[off + 12..off + 16].try_into().unwrap());
        let kind = PatchKind::from_u8(data[off + 16]).ok_or_else(|| {
            FwprepError::invalid(
                "cache_patches",
                format!("unknown patch kind {}", data[off + 16]),
            )
        })?;
        out.push(InstructionPatch {
            vm_addr,
            original_insn,
            patched_insn,
            kind,
        });
    }
    Ok(out)
}
