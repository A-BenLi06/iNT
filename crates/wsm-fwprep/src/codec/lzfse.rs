use crate::error::{FwprepError, Result};

const MAGIC_ENDOFSTREAM: u32 = 0x2478_7662; // "bvx$"
const MAGIC_UNCOMPRESSED: u32 = 0x2D78_7662; // "bvx-"
const MAGIC_LZFSE_V1: u32 = 0x3178_7662; // "bvx1"
const MAGIC_LZFSE_V2: u32 = 0x3278_7662; // "bvx2"
const MAGIC_LZVN: u32 = 0x6E78_7662; // "bvxn"

const ENCODE_L_SYMBOLS: usize = 20;
const ENCODE_M_SYMBOLS: usize = 20;
const ENCODE_D_SYMBOLS: usize = 64;
const ENCODE_LITERAL_SYMBOLS: usize = 256;

const ENCODE_L_STATES: usize = 64;
const ENCODE_M_STATES: usize = 64;
const ENCODE_D_STATES: usize = 256;
const ENCODE_LITERAL_STATES: usize = 1024;

const L_EXTRA_BITS: [u8; ENCODE_L_SYMBOLS] =
    [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 3, 5, 8];
const L_BASE_VALUE: [i32; ENCODE_L_SYMBOLS] = [
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 20, 28, 60,
];

const M_EXTRA_BITS: [u8; ENCODE_M_SYMBOLS] =
    [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3, 5, 8, 11];
const M_BASE_VALUE: [i32; ENCODE_M_SYMBOLS] = [
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 24, 56, 312,
];

const D_EXTRA_BITS: [u8; ENCODE_D_SYMBOLS] = [
    0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 6, 6, 6, 6, 7, 7, 7, 7,
    8, 8, 8, 8, 9, 9, 9, 9, 10, 10, 10, 10, 11, 11, 11, 11, 12, 12, 12, 12, 13, 13, 13, 13, 14, 14,
    14, 14, 15, 15, 15, 15,
];
const D_BASE_VALUE: [i32; ENCODE_D_SYMBOLS] = [
    0, 1, 2, 3, 4, 6, 8, 10, 12, 16, 20, 24, 28, 36, 44, 52, 60, 76, 92, 108, 124, 156, 188, 220,
    252, 316, 380, 444, 508, 636, 764, 892, 1020, 1276, 1532, 1788, 2044, 2556, 3068, 3580, 4092,
    5116, 6140, 7164, 8188, 10236, 12284, 14332, 16380, 20476, 24572, 28668, 32764, 40956, 49148,
    57340, 65532, 81916, 98300, 114684, 131068, 163836, 196604, 229372,
];

#[inline]
fn read_u32_le(data: &[u8], off: usize) -> Result<u32> {
    if off + 4 > data.len() {
        return Err(FwprepError::invalid("lzfse", "unexpected EOF reading u32"));
    }
    Ok(u32::from_le_bytes(data[off..off + 4].try_into().unwrap()))
}

#[inline]
fn read_u64_le(data: &[u8], off: usize) -> Result<u64> {
    if off + 8 > data.len() {
        return Err(FwprepError::invalid("lzfse", "unexpected EOF reading u64"));
    }
    Ok(u64::from_le_bytes(data[off..off + 8].try_into().unwrap()))
}

#[inline]
fn extract_bits(val: u64, start: u32, width: u32) -> u64 {
    if width == 0 {
        return 0;
    }
    if width >= 64 {
        val >> start
    } else {
        (val >> start) & ((1u64 << width) - 1)
    }
}

/// Decompress an LZFSE stream (`bvx-`, `bvx1`, `bvx2`, `bvxn`, `bvx$`).
pub fn decompress_lzfse(input: &[u8]) -> Result<Vec<u8>> {
    let mut out = Vec::new();
    let mut pos = 0usize;

    while pos < input.len() {
        if pos + 4 > input.len() {
            return Err(FwprepError::invalid(
                "lzfse",
                "truncated block magic at end of stream",
            ));
        }
        let magic = read_u32_le(input, pos)?;
        match magic {
            MAGIC_ENDOFSTREAM => {
                break;
            }
            MAGIC_UNCOMPRESSED => {
                if pos + 8 > input.len() {
                    return Err(FwprepError::invalid(
                        "lzfse",
                        "truncated bvx- uncompressed header",
                    ));
                }
                let n_raw = read_u32_le(input, pos + 4)? as usize;
                pos += 8;
                if pos + n_raw > input.len() {
                    return Err(FwprepError::invalid(
                        "lzfse",
                        "truncated bvx- uncompressed payload",
                    ));
                }
                out.extend_from_slice(&input[pos..pos + n_raw]);
                pos += n_raw;
            }
            MAGIC_LZVN => {
                if pos + 12 > input.len() {
                    return Err(FwprepError::invalid("lzfse", "truncated bvxn header"));
                }
                let n_raw = read_u32_le(input, pos + 4)? as usize;
                let n_payload = read_u32_le(input, pos + 8)? as usize;
                pos += 12;
                if pos + n_payload > input.len() {
                    return Err(FwprepError::invalid("lzfse", "truncated bvxn payload"));
                }
                let before = out.len();
                decompress_lzvn_into(&input[pos..pos + n_payload], &mut out, Some(n_raw))?;
                if out.len() - before != n_raw {
                    return Err(FwprepError::invalid(
                        "lzfse",
                        format!(
                            "bvxn decoded size mismatch: expected {}, got {}",
                            n_raw,
                            out.len() - before
                        ),
                    ));
                }
                pos += n_payload;
            }
            MAGIC_LZFSE_V1 => {
                let (header, header_size) = parse_v1_header(&input[pos..])?;
                pos += header_size;
                let payload_size =
                    header.n_literal_payload_bytes as usize + header.n_lmd_payload_bytes as usize;
                if pos + payload_size > input.len() {
                    return Err(FwprepError::invalid("lzfse", "truncated bvx1 payload"));
                }
                decode_lzfse_block(&header, &input[pos..pos + payload_size], &mut out)?;
                pos += payload_size;
            }
            MAGIC_LZFSE_V2 => {
                let (header, header_size) = parse_v2_header(&input[pos..])?;
                pos += header_size;
                let payload_size =
                    header.n_literal_payload_bytes as usize + header.n_lmd_payload_bytes as usize;
                if pos + payload_size > input.len() {
                    return Err(FwprepError::invalid("lzfse", "truncated bvx2 payload"));
                }
                decode_lzfse_block(&header, &input[pos..pos + payload_size], &mut out)?;
                pos += payload_size;
            }
            other => {
                return Err(FwprepError::invalid(
                    "lzfse",
                    format!("unknown LZFSE block magic 0x{other:08x} at offset {pos}"),
                ));
            }
        }
    }

    Ok(out)
}

/// Encode raw bytes into a valid LZFSE `bvx-` + `bvx$` container (useful for tests/fixtures).
pub fn encode_lzfse_uncompressed(raw: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(raw.len() + 12);
    out.extend_from_slice(&MAGIC_UNCOMPRESSED.to_le_bytes());
    out.extend_from_slice(&(raw.len() as u32).to_le_bytes());
    out.extend_from_slice(raw);
    out.extend_from_slice(&MAGIC_ENDOFSTREAM.to_le_bytes());
    out
}

/// Encode raw bytes into a valid LZFSE `bvxn` (LZVN) + `bvx$` container.
pub fn encode_lzfse_lzvn(raw: &[u8]) -> Vec<u8> {
    let payload = encode_lzvn_literals(raw);
    let mut out = Vec::with_capacity(payload.len() + 16);
    out.extend_from_slice(&MAGIC_LZVN.to_le_bytes());
    out.extend_from_slice(&(raw.len() as u32).to_le_bytes());
    out.extend_from_slice(&(payload.len() as u32).to_le_bytes());
    out.extend_from_slice(&payload);
    out.extend_from_slice(&MAGIC_ENDOFSTREAM.to_le_bytes());
    out
}

/// Encode bytes as valid LZVN literal opcodes + EOS (`0x06`).
pub fn encode_lzvn_literals(raw: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(raw.len() + 16);
    let mut pos = 0usize;
    while pos < raw.len() {
        let rem = raw.len() - pos;
        if rem >= 16 {
            let chunk = rem.min(255 + 16);
            out.push(0xE0);
            out.push((chunk - 16) as u8);
            out.extend_from_slice(&raw[pos..pos + chunk]);
            pos += chunk;
        } else {
            out.push(0xE0 | (rem as u8));
            out.extend_from_slice(&raw[pos..pos + rem]);
            pos += rem;
        }
    }
    out.push(0x06); // EOS
    out
}

/// Decompress a raw LZVN stream (used by APFS decmpfs type 7/8 and LZFSE `bvxn` blocks).
pub fn decompress_lzvn(input: &[u8], expected_size: Option<usize>) -> Result<Vec<u8>> {
    let mut out = Vec::with_capacity(expected_size.unwrap_or(input.len() * 2));
    decompress_lzvn_into(input, &mut out, expected_size)?;
    Ok(out)
}

fn copy_match(out: &mut Vec<u8>, distance: usize, length: usize) -> Result<()> {
    if distance == 0 || distance > out.len() {
        return Err(FwprepError::invalid(
            "lzvn",
            format!(
                "invalid match distance {distance} (output len {})",
                out.len()
            ),
        ));
    }
    out.reserve(length);
    for _ in 0..length {
        let b = out[out.len() - distance];
        out.push(b);
    }
    Ok(())
}

fn decompress_lzvn_into(
    input: &[u8],
    out: &mut Vec<u8>,
    expected_size: Option<usize>,
) -> Result<()> {
    let start_out = out.len();
    let mut pos = 0usize;
    let mut last_distance = 0usize;

    while pos < input.len() {
        if let Some(exp) = expected_size
            && out.len() - start_out >= exp
        {
            break;
        }
        let op = input[pos];
        pos += 1;

        match op {
            // EOS
            0x06 => break,
            // NOP
            0x0E | 0x16 => continue,
            // Large literal: 0xE0, L = next_byte + 16
            0xE0 => {
                if pos >= input.len() {
                    return Err(FwprepError::invalid("lzvn", "truncated large literal"));
                }
                let l = input[pos] as usize + 16;
                pos += 1;
                if pos + l > input.len() {
                    return Err(FwprepError::invalid("lzvn", "truncated large literal data"));
                }
                out.extend_from_slice(&input[pos..pos + l]);
                pos += l;
            }
            // Small literal: 0xE1..=0xEF, L = op & 0x0F
            0xE1..=0xEF => {
                let l = (op & 0x0F) as usize;
                if pos + l > input.len() {
                    return Err(FwprepError::invalid("lzvn", "truncated small literal data"));
                }
                out.extend_from_slice(&input[pos..pos + l]);
                pos += l;
            }
            // Large match: 0xF0, M = next_byte + 16
            0xF0 => {
                if pos >= input.len() {
                    return Err(FwprepError::invalid("lzvn", "truncated large match"));
                }
                let m = input[pos] as usize + 16;
                pos += 1;
                copy_match(out, last_distance, m)?;
            }
            // Small match: 0xF1..=0xFF, M = op & 0x0F
            0xF1..=0xFF => {
                let m = (op & 0x0F) as usize;
                copy_match(out, last_distance, m)?;
            }
            // Undefined opcodes
            0x1E | 0x26 | 0x2E | 0x36 | 0x3E | 0x70..=0x7F | 0xD0..=0xDF => {
                return Err(FwprepError::invalid(
                    "lzvn",
                    format!("invalid LZVN opcode 0x{op:02x}"),
                ));
            }
            // Medium distance: 101LLMMM DDDDDDDD DDDDDDDD (0xA0..=0xBF)
            0xA0..=0xBF => {
                if pos + 2 > input.len() {
                    return Err(FwprepError::invalid("lzvn", "truncated med-D opcode"));
                }
                let b1 = input[pos] as usize;
                let b2 = input[pos + 1] as usize;
                pos += 2;
                let l = ((op >> 3) & 0x03) as usize;
                let m = ((((op & 0x07) as usize) << 2) | (b1 & 0x03)) + 3;
                let d = ((b1 >> 2) | (b2 << 6)) as usize;
                if pos + l > input.len() {
                    return Err(FwprepError::invalid("lzvn", "truncated med-D literals"));
                }
                out.extend_from_slice(&input[pos..pos + l]);
                pos += l;
                last_distance = d;
                copy_match(out, d, m)?;
            }
            // Other opcodes categorized by low 3 bits
            _ => {
                let low3 = op & 0x07;
                if low3 == 0x06 {
                    // Pre-D: LLLMMM110 (0x46, 0x4E, ... actually low3==6 & op>=0x40)
                    let l = ((op >> 6) & 0x03) as usize;
                    let m = (((op >> 3) & 0x07) as usize) + 3;
                    if pos + l > input.len() {
                        return Err(FwprepError::invalid("lzvn", "truncated pre-D literals"));
                    }
                    out.extend_from_slice(&input[pos..pos + l]);
                    pos += l;
                    copy_match(out, last_distance, m)?;
                } else if low3 == 0x07 {
                    // Large-D: LLLMMM111 DDDDDDDD DDDDDDDD
                    if pos + 2 > input.len() {
                        return Err(FwprepError::invalid("lzvn", "truncated large-D opcode"));
                    }
                    let d = u16::from_le_bytes([input[pos], input[pos + 1]]) as usize;
                    pos += 2;
                    let l = ((op >> 6) & 0x03) as usize;
                    let m = (((op >> 3) & 0x07) as usize) + 3;
                    if pos + l > input.len() {
                        return Err(FwprepError::invalid("lzvn", "truncated large-D literals"));
                    }
                    out.extend_from_slice(&input[pos..pos + l]);
                    pos += l;
                    last_distance = d;
                    copy_match(out, d, m)?;
                } else {
                    // Small-D: LLLMMMDDD DDDDDDDD
                    if pos >= input.len() {
                        return Err(FwprepError::invalid("lzvn", "truncated small-D opcode"));
                    }
                    let b1 = input[pos] as usize;
                    pos += 1;
                    let l = ((op >> 6) & 0x03) as usize;
                    let m = (((op >> 3) & 0x07) as usize) + 3;
                    let d = (((op & 0x07) as usize) << 8) | b1;
                    if pos + l > input.len() {
                        return Err(FwprepError::invalid("lzvn", "truncated small-D literals"));
                    }
                    out.extend_from_slice(&input[pos..pos + l]);
                    pos += l;
                    last_distance = d;
                    copy_match(out, d, m)?;
                }
            }
        }
    }

    Ok(())
}

struct CompressedBlockHeaderV1 {
    n_raw_bytes: u32,
    n_literals: u32,
    n_matches: u32,
    n_literal_payload_bytes: u32,
    n_lmd_payload_bytes: u32,
    literal_bits: i32,
    literal_state: [u16; 4],
    lmd_bits: i32,
    l_state: u16,
    m_state: u16,
    d_state: u16,
    l_freq: [u16; ENCODE_L_SYMBOLS],
    m_freq: [u16; ENCODE_M_SYMBOLS],
    d_freq: [u16; ENCODE_D_SYMBOLS],
    literal_freq: [u16; ENCODE_LITERAL_SYMBOLS],
}

fn parse_v1_header(data: &[u8]) -> Result<(CompressedBlockHeaderV1, usize)> {
    const TOTAL_FREQ: usize =
        ENCODE_L_SYMBOLS + ENCODE_M_SYMBOLS + ENCODE_D_SYMBOLS + ENCODE_LITERAL_SYMBOLS;
    const HEADER_SIZE: usize = 4 + 4 * 5 + 4 + 8 + 4 + 6 + TOTAL_FREQ * 2;
    if data.len() < HEADER_SIZE {
        return Err(FwprepError::invalid("lzfse", "truncated bvx1 header"));
    }
    let n_raw_bytes = read_u32_le(data, 4)?;
    let n_literals = read_u32_le(data, 8)?;
    let n_matches = read_u32_le(data, 12)?;
    let n_literal_payload_bytes = read_u32_le(data, 16)?;
    let n_lmd_payload_bytes = read_u32_le(data, 20)?;
    let literal_bits = read_u32_le(data, 24)? as i32;
    let mut literal_state = [0u16; 4];
    for (i, s) in literal_state.iter_mut().enumerate() {
        *s = u16::from_le_bytes([data[28 + i * 2], data[29 + i * 2]]);
    }
    let lmd_bits = read_u32_le(data, 36)? as i32;
    let l_state = u16::from_le_bytes([data[40], data[41]]);
    let m_state = u16::from_le_bytes([data[42], data[43]]);
    let d_state = u16::from_le_bytes([data[44], data[45]]);

    let mut off = 46usize;
    let mut l_freq = [0u16; ENCODE_L_SYMBOLS];
    for f in &mut l_freq {
        *f = u16::from_le_bytes([data[off], data[off + 1]]);
        off += 2;
    }
    let mut m_freq = [0u16; ENCODE_M_SYMBOLS];
    for f in &mut m_freq {
        *f = u16::from_le_bytes([data[off], data[off + 1]]);
        off += 2;
    }
    let mut d_freq = [0u16; ENCODE_D_SYMBOLS];
    for f in &mut d_freq {
        *f = u16::from_le_bytes([data[off], data[off + 1]]);
        off += 2;
    }
    let mut literal_freq = [0u16; ENCODE_LITERAL_SYMBOLS];
    for f in &mut literal_freq {
        *f = u16::from_le_bytes([data[off], data[off + 1]]);
        off += 2;
    }

    Ok((
        CompressedBlockHeaderV1 {
            n_raw_bytes,
            n_literals,
            n_matches,
            n_literal_payload_bytes,
            n_lmd_payload_bytes,
            literal_bits,
            literal_state,
            lmd_bits,
            l_state,
            m_state,
            d_state,
            l_freq,
            m_freq,
            d_freq,
            literal_freq,
        },
        HEADER_SIZE,
    ))
}

fn parse_v2_header(data: &[u8]) -> Result<(CompressedBlockHeaderV1, usize)> {
    if data.len() < 32 {
        return Err(FwprepError::invalid("lzfse", "truncated bvx2 header"));
    }
    let n_raw_bytes = read_u32_le(data, 4)?;
    let pf0 = read_u64_le(data, 8)?;
    let pf1 = read_u64_le(data, 16)?;
    let pf2 = read_u64_le(data, 24)?;

    let n_literals = extract_bits(pf0, 0, 20) as u32;
    let n_literal_payload_bytes = extract_bits(pf0, 20, 20) as u32;
    let literal_bits = extract_bits(pf0, 60, 3) as i32 - 7;
    let literal_state = [
        extract_bits(pf1, 0, 10) as u16,
        extract_bits(pf1, 10, 10) as u16,
        extract_bits(pf1, 20, 10) as u16,
        extract_bits(pf1, 30, 10) as u16,
    ];

    let n_matches = extract_bits(pf0, 40, 20) as u32;
    let n_lmd_payload_bytes = extract_bits(pf1, 40, 20) as u32;
    let lmd_bits = extract_bits(pf1, 60, 3) as i32 - 7;

    let header_size = extract_bits(pf2, 0, 32) as usize;
    let l_state = extract_bits(pf2, 32, 10) as u16;
    let m_state = extract_bits(pf2, 42, 10) as u16;
    let d_state = extract_bits(pf2, 52, 10) as u16;

    if header_size < 32 || header_size > data.len() {
        return Err(FwprepError::invalid(
            "lzfse",
            format!("invalid bvx2 header_size {header_size}"),
        ));
    }

    let mut freqs =
        [0u16; ENCODE_L_SYMBOLS + ENCODE_M_SYMBOLS + ENCODE_D_SYMBOLS + ENCODE_LITERAL_SYMBOLS];
    decode_v2_freq_table(&data[32..header_size], &mut freqs)?;

    let mut l_freq = [0u16; ENCODE_L_SYMBOLS];
    let mut m_freq = [0u16; ENCODE_M_SYMBOLS];
    let mut d_freq = [0u16; ENCODE_D_SYMBOLS];
    let mut literal_freq = [0u16; ENCODE_LITERAL_SYMBOLS];

    let mut idx = 0;
    l_freq.copy_from_slice(&freqs[idx..idx + ENCODE_L_SYMBOLS]);
    idx += ENCODE_L_SYMBOLS;
    m_freq.copy_from_slice(&freqs[idx..idx + ENCODE_M_SYMBOLS]);
    idx += ENCODE_M_SYMBOLS;
    d_freq.copy_from_slice(&freqs[idx..idx + ENCODE_D_SYMBOLS]);
    idx += ENCODE_D_SYMBOLS;
    literal_freq.copy_from_slice(&freqs[idx..idx + ENCODE_LITERAL_SYMBOLS]);

    Ok((
        CompressedBlockHeaderV1 {
            n_raw_bytes,
            n_literals,
            n_matches,
            n_literal_payload_bytes,
            n_lmd_payload_bytes,
            literal_bits,
            literal_state,
            lmd_bits,
            l_state,
            m_state,
            d_state,
            l_freq,
            m_freq,
            d_freq,
            literal_freq,
        },
        header_size,
    ))
}

fn decode_v2_freq_table(src: &[u8], out: &mut [u16]) -> Result<()> {
    // Prefix table from Apple's reference LZFSE implementation.
    const FREQ_NBITS: [u8; 32] = [
        2, 3, 2, 5, 2, 3, 2, 8, 2, 3, 2, 5, 2, 3, 2, 14, 2, 3, 2, 5, 2, 3, 2, 8, 2, 3, 2, 5, 2, 3,
        2, 14,
    ];
    const FREQ_VALUE: [i16; 32] = [
        0, 2, 1, 4, 0, 3, 1, -1, 0, 2, 1, 5, 0, 3, 1, -1, 0, 2, 1, 6, 0, 3, 1, -1, 0, 2, 1, 7, 0,
        3, 1, -1,
    ];

    let mut accum: u32 = 0;
    let mut accum_nbits: u32 = 0;
    let mut pos = 0usize;

    for slot in out.iter_mut() {
        while accum_nbits < 16 && pos < src.len() {
            accum |= (src[pos] as u32) << accum_nbits;
            accum_nbits += 8;
            pos += 1;
        }
        let b = (accum & 31) as usize;
        let nbits = FREQ_NBITS[b] as u32;
        if accum_nbits < nbits {
            return Err(FwprepError::invalid(
                "lzfse",
                "truncated bvx2 frequency table",
            ));
        }
        let val = if nbits == 8 {
            8 + ((accum >> 4) & 0x0F) as u16
        } else if nbits == 14 {
            24 + ((accum >> 4) & 0x3FF) as u16
        } else {
            FREQ_VALUE[b] as u16
        };
        accum >>= nbits;
        accum_nbits -= nbits;
        *slot = val;
    }

    Ok(())
}

#[derive(Clone, Copy, Default)]
struct FseDecoderEntry {
    k: i8,
    symbol: u8,
    delta: i16,
}

#[derive(Clone, Copy, Default)]
struct FseValueDecoderEntry {
    total_bits: u8,
    value_bits: u8,
    delta: i16,
    vbase: i32,
}

fn fse_init_decoder_table(
    nstates: usize,
    freq: &[u16],
    table: &mut [FseDecoderEntry],
) -> Result<()> {
    let mut sum: usize = 0;
    for &f in freq {
        sum += f as usize;
    }
    if sum != nstates {
        return Err(FwprepError::invalid(
            "lzfse",
            format!("FSE literal frequency sum {sum} != {nstates}"),
        ));
    }

    let n_clz = (nstates as u32).leading_zeros();
    let mut idx = 0usize;
    for (sym, &f_u16) in freq.iter().enumerate() {
        let f = f_u16 as usize;
        if f == 0 {
            continue;
        }
        let k = (f as u32).leading_zeros() as i32 - n_clz as i32;
        let j0 = ((2 * nstates) >> k) - f;
        for j in 0..f {
            let entry = if j < j0 {
                FseDecoderEntry {
                    k: k as i8,
                    symbol: sym as u8,
                    delta: (((f + j) << k) as i32 - nstates as i32) as i16,
                }
            } else {
                FseDecoderEntry {
                    k: (k - 1) as i8,
                    symbol: sym as u8,
                    delta: ((j - j0) << (k - 1)) as i16,
                }
            };
            if idx >= table.len() {
                return Err(FwprepError::invalid("lzfse", "FSE table overflow"));
            }
            table[idx] = entry;
            idx += 1;
        }
    }
    Ok(())
}

fn fse_init_value_decoder_table(
    nstates: usize,
    freq: &[u16],
    vbits: &[u8],
    vbase: &[i32],
    table: &mut [FseValueDecoderEntry],
) -> Result<()> {
    let mut sum: usize = 0;
    for &f in freq {
        sum += f as usize;
    }
    if sum != nstates {
        return Err(FwprepError::invalid(
            "lzfse",
            format!("FSE value frequency sum {sum} != {nstates}"),
        ));
    }

    let n_clz = (nstates as u32).leading_zeros();
    let mut idx = 0usize;
    for (sym, &f_u16) in freq.iter().enumerate() {
        let f = f_u16 as usize;
        if f == 0 {
            continue;
        }
        let k = (f as u32).leading_zeros() as i32 - n_clz as i32;
        let j0 = ((2 * nstates) >> k) - f;
        let vb = vbits[sym];
        let base = vbase[sym];
        for j in 0..f {
            let entry = if j < j0 {
                FseValueDecoderEntry {
                    total_bits: (k as u8) + vb,
                    value_bits: vb,
                    delta: (((f + j) << k) as i32 - nstates as i32) as i16,
                    vbase: base,
                }
            } else {
                FseValueDecoderEntry {
                    total_bits: ((k - 1) as u8) + vb,
                    value_bits: vb,
                    delta: ((j - j0) << (k - 1)) as i16,
                    vbase: base,
                }
            };
            if idx >= table.len() {
                return Err(FwprepError::invalid("lzfse", "FSE value table overflow"));
            }
            table[idx] = entry;
            idx += 1;
        }
    }
    Ok(())
}

struct FseInStream<'a> {
    buf: &'a [u8],
    pos: usize,
    accum: u64,
    accum_nbits: i32,
}

impl<'a> FseInStream<'a> {
    fn init(buf: &'a [u8], nbits: i32) -> Result<Self> {
        let mut s = Self {
            buf,
            pos: buf.len(),
            accum: 0,
            accum_nbits: 0,
        };
        if nbits != 0 {
            // Apple LZFSE fse_in_init64:
            // nbits is in [-7, 0]. Subtract 8 bytes from end (or fewer if buf < 8),
            // load little-endian u64, and set accum_nbits = nbits + 64 (or nbytes*8 + nbits).
            let nbytes = s.pos.min(8);
            s.pos -= nbytes;
            let mut v = 0u64;
            for i in 0..nbytes {
                v |= (s.buf[s.pos + i] as u64) << (i * 8);
            }
            s.accum = v;
            s.accum_nbits = (nbytes as i32) * 8 + nbits;
        } else if s.pos >= 8 {
            s.pos -= 8;
            s.accum = u64::from_le_bytes(s.buf[s.pos..s.pos + 8].try_into().unwrap());
            s.accum_nbits = 64;
        } else {
            let nbytes = s.pos;
            s.pos = 0;
            let mut v = 0u64;
            for i in 0..nbytes {
                v |= (s.buf[i] as u64) << (i * 8);
            }
            s.accum = v;
            s.accum_nbits = (nbytes as i32) * 8;
        }
        Ok(s)
    }

    #[inline]
    fn flush(&mut self) {
        while self.accum_nbits <= 56 && self.pos > 0 {
            self.pos -= 1;
            self.accum = (self.accum << 8) | (self.buf[self.pos] as u64);
            self.accum_nbits += 8;
        }
    }

    #[inline]
    fn pull(&mut self, n: i32) -> u64 {
        if n == 0 {
            return 0;
        }
        self.accum_nbits -= n;
        let shift = self.accum_nbits.max(0) as u32;
        if n >= 64 {
            self.accum
        } else {
            (self.accum >> shift) & ((1u64 << n) - 1)
        }
    }
}

fn decode_lzfse_block(
    h: &CompressedBlockHeaderV1,
    payload: &[u8],
    out: &mut Vec<u8>,
) -> Result<()> {
    let lit_end = h.n_literal_payload_bytes as usize;
    let lit_payload = &payload[..lit_end];
    let lmd_payload = &payload[lit_end..];

    let mut lit_table = vec![FseDecoderEntry::default(); ENCODE_LITERAL_STATES];
    fse_init_decoder_table(ENCODE_LITERAL_STATES, &h.literal_freq, &mut lit_table)?;

    let mut l_table = vec![FseValueDecoderEntry::default(); ENCODE_L_STATES];
    fse_init_value_decoder_table(
        ENCODE_L_STATES,
        &h.l_freq,
        &L_EXTRA_BITS,
        &L_BASE_VALUE,
        &mut l_table,
    )?;

    let mut m_table = vec![FseValueDecoderEntry::default(); ENCODE_M_STATES];
    fse_init_value_decoder_table(
        ENCODE_M_STATES,
        &h.m_freq,
        &M_EXTRA_BITS,
        &M_BASE_VALUE,
        &mut m_table,
    )?;

    let mut d_table = vec![FseValueDecoderEntry::default(); ENCODE_D_STATES];
    fse_init_value_decoder_table(
        ENCODE_D_STATES,
        &h.d_freq,
        &D_EXTRA_BITS,
        &D_BASE_VALUE,
        &mut d_table,
    )?;

    // Decode literals (4 interleaved streams)
    let mut literals = Vec::with_capacity(h.n_literals as usize + 4);
    let mut lit_in = FseInStream::init(lit_payload, h.literal_bits)?;
    let mut st = h.literal_state;
    let n_groups = (h.n_literals as usize).div_ceil(4);
    for _ in 0..n_groups {
        lit_in.flush();
        for s in &mut st {
            let e = lit_table[(*s as usize) & (ENCODE_LITERAL_STATES - 1)];
            let bits = lit_in.pull(e.k as i32) as i32;
            *s = (e.delta as i32 + bits) as u16;
            literals.push(e.symbol);
        }
    }
    literals.truncate(h.n_literals as usize);

    // Decode LMD stream and reconstruct output
    let mut lmd_in = FseInStream::init(lmd_payload, h.lmd_bits)?;
    let (mut l_state, mut m_state, mut d_state) =
        (h.l_state as usize, h.m_state as usize, h.d_state as usize);

    let start_out = out.len();
    let mut lit_pos = 0usize;
    let mut last_d = 0usize;

    for _ in 0..h.n_matches {
        lmd_in.flush();

        let le = l_table[l_state & (ENCODE_L_STATES - 1)];
        let l_bits = lmd_in.pull(le.total_bits as i32);
        let l_val = le.vbase + (l_bits & ((1u64 << le.value_bits) - 1)) as i32;
        l_state = (le.delta as i32 + (l_bits >> le.value_bits) as i32) as usize;

        let me = m_table[m_state & (ENCODE_M_STATES - 1)];
        let m_bits = lmd_in.pull(me.total_bits as i32);
        let m_val = me.vbase + (m_bits & ((1u64 << me.value_bits) - 1)) as i32;
        m_state = (me.delta as i32 + (m_bits >> me.value_bits) as i32) as usize;

        let de = d_table[d_state & (ENCODE_D_STATES - 1)];
        let d_bits = lmd_in.pull(de.total_bits as i32);
        let d_val = de.vbase + (d_bits & ((1u64 << de.value_bits) - 1)) as i32;
        d_state = (de.delta as i32 + (d_bits >> de.value_bits) as i32) as usize;

        let d = if d_val == 0 { last_d } else { d_val as usize };
        last_d = d;

        let l_usize = l_val as usize;
        if lit_pos + l_usize > literals.len() {
            return Err(FwprepError::invalid(
                "lzfse",
                "literal buffer underrun during LMD decode",
            ));
        }
        out.extend_from_slice(&literals[lit_pos..lit_pos + l_usize]);
        lit_pos += l_usize;

        if m_val > 0 {
            copy_match(out, d, m_val as usize)?;
        }
    }

    // In Apple LZFSE, `n_raw_bytes` is the total output size of the block; trailing
    // literals beyond the last LMD match (if any) are handled by the final match entry
    // (or `m_val == 0`). Do NOT blindly append leftover literals past `n_raw_bytes`, as
    // 4-way literal decoding can decode up to 3 padding bytes at the end of a group.
    // Wait: if we still have fewer than n_raw_bytes, append remaining literals up to n_raw_bytes.
    let decoded_now = out.len() - start_out;
    if decoded_now < h.n_raw_bytes as usize && lit_pos < literals.len() {
        let need = (h.n_raw_bytes as usize) - decoded_now;
        let avail = literals.len() - lit_pos;
        let take = need.min(avail);
        out.extend_from_slice(&literals[lit_pos..lit_pos + take]);
    }

    let decoded = out.len() - start_out;
    if decoded != h.n_raw_bytes as usize {
        return Err(FwprepError::invalid(
            "lzfse",
            format!(
                "LZFSE block size mismatch: expected {}, got {}",
                h.n_raw_bytes, decoded
            ),
        ));
    }

    Ok(())
}
