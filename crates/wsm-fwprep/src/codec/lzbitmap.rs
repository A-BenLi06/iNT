//! Pure Rust Apple `LZBITMAP` (`ZBM\x09`) decompressor for APFS `decmpfs` types 13 and 14
//! (used by macOS `Cryptex1,SystemOS` `dyld_shared_cache_arm64e` and system binaries).

use crate::error::{FwprepError, Result};

/// Decompress an Apple `ZBM\x09` (`LZBITMAP`) stream into a byte vector.
pub fn decompress_lzbitmap(src: &[u8], expected_size: Option<usize>) -> Result<Vec<u8>> {
    if src.len() < 4 || &src[0..3] != b"ZBM" || (src[3] & 0xF0) != 0 {
        return Err(FwprepError::invalid("lzbitmap", "missing ZBM magic"));
    }
    let flags = src[3];
    if flags != 9 {
        return Err(FwprepError::unsupported(
            "lzbitmap",
            format!("unsupported LZBITMAP flags 0x{flags:02x}"),
        ));
    }

    let mut out = Vec::with_capacity(expected_size.unwrap_or(src.len() * 2));
    let mut pos = 4usize;

    while pos + 6 <= src.len() {
        let compressed_size = read_u24(src, pos);
        let uncompressed_size = read_u24(src, pos + 3);

        if compressed_size == 6 {
            break;
        }
        if compressed_size < 6 || pos + compressed_size > src.len() {
            return Err(FwprepError::invalid(
                "lzbitmap",
                format!(
                    "invalid block compressed_size={compressed_size} at offset {pos} (src len {})",
                    src.len()
                ),
            ));
        }

        if compressed_size == uncompressed_size + 6 {
            out.extend_from_slice(&src[pos + 6..pos + 6 + uncompressed_size]);
            pos += compressed_size;
            continue;
        }

        if compressed_size < 15 + 17 {
            return Err(FwprepError::invalid(
                "lzbitmap",
                "truncated compressed block",
            ));
        }

        let blk = &src[pos..pos + compressed_size];
        let distances_offset = read_u24(blk, 6);
        let bitmap_offset = read_u24(blk, 9);
        let token_offset = read_u24(blk, 12);

        if distances_offset < 15
            || bitmap_offset < distances_offset
            || token_offset < bitmap_offset
            || token_offset + 17 > compressed_size
        {
            return Err(FwprepError::invalid(
                "lzbitmap",
                "invalid substream offsets",
            ));
        }

        let literals = &blk[15..distances_offset];
        let distances = &blk[distances_offset..bitmap_offset];
        let bitmaps = &blk[bitmap_offset..token_offset];
        let token_bytes = &blk[token_offset..compressed_size - 17];
        let map_tail = &blk[compressed_size - 17..compressed_size];

        const TKN_SPLIT: usize = 3;
        let mut token_map_bmp = [0u8; 16];
        let mut token_map_tkn = [0u8; 16];
        for n in 0..TKN_SPLIT {
            token_map_bmp[n] = 0;
            token_map_tkn[n] = n as u8;
        }

        let mut bitbuf: u32 = 0;
        let mut nbits: u32 = 0;
        let mut mp = 0usize;
        for n in TKN_SPLIT..15 {
            while nbits < 10 {
                if mp >= map_tail.len() {
                    return Err(FwprepError::invalid("lzbitmap", "truncated token map tail"));
                }
                bitbuf |= (map_tail[mp] as u32) << nbits;
                nbits += 8;
                mp += 1;
            }
            token_map_bmp[n] = (bitbuf & 0xFF) as u8;
            token_map_tkn[n] = ((bitbuf >> 8) & 0x3) as u8;
            bitbuf >>= 10;
            nbits -= 10;
        }

        let ntoken = uncompressed_size.div_ceil(8);
        let mut raw_nibbles = Vec::with_capacity(token_bytes.len() * 2);
        for &b in token_bytes {
            raw_nibbles.push(b & 0x0F);
            raw_nibbles.push(b >> 4);
        }

        let mut tokens = Vec::with_capacity(ntoken);
        let mut idx = 0usize;
        while idx < raw_nibbles.len() && tokens.len() < ntoken {
            let t = raw_nibbles[idx];
            if t == 0x0F {
                if idx == 0 {
                    return Err(FwprepError::invalid("lzbitmap", "leading 0xF RLE token"));
                }
                let prev = raw_nibbles[idx - 1];
                let mut rlecnt = 3usize;
                loop {
                    idx += 1;
                    if idx >= raw_nibbles.len() {
                        break;
                    }
                    let extra = raw_nibbles[idx];
                    rlecnt += extra as usize;
                    if extra != 0x0F {
                        break;
                    }
                }
                for _ in 0..rlecnt {
                    if tokens.len() < ntoken {
                        tokens.push(prev);
                    }
                }
            } else {
                tokens.push(t);
            }
            idx += 1;
        }

        if tokens.len() < ntoken {
            return Err(FwprepError::invalid(
                "lzbitmap",
                format!("decoded {} tokens < expected {ntoken}", tokens.len()),
            ));
        }

        let block_start = out.len();
        let block_target = block_start + uncompressed_size;
        out.reserve(uncompressed_size);

        let mut dist: usize = 8;
        let mut dp = 0usize;
        let mut bp = 0usize;
        let mut lp = 0usize;

        for &t_u8 in &tokens[..ntoken] {
            let t = t_u8 as usize;
            let mut bmp = if t < TKN_SPLIT {
                if bp >= bitmaps.len() {
                    return Err(FwprepError::invalid("lzbitmap", "bitmap stream underrun"));
                }
                let v = bitmaps[bp];
                bp += 1;
                v
            } else {
                token_map_bmp[t]
            };

            let tkn = token_map_tkn[t];
            if tkn == 1 {
                if dp >= distances.len() {
                    return Err(FwprepError::invalid(
                        "lzbitmap",
                        "distance stream underrun (u8)",
                    ));
                }
                dist = distances[dp] as usize;
                dp += 1;
            } else if tkn == 2 {
                if dp + 2 > distances.len() {
                    return Err(FwprepError::invalid(
                        "lzbitmap",
                        "distance stream underrun (u16)",
                    ));
                }
                dist = (distances[dp] as usize) | ((distances[dp + 1] as usize) << 8);
                dp += 2;
            }

            for _ in 0..8 {
                if out.len() >= block_target {
                    break;
                }
                if (bmp & 1) != 0 {
                    if lp >= literals.len() {
                        return Err(FwprepError::invalid("lzbitmap", "literal stream underrun"));
                    }
                    out.push(literals[lp]);
                    lp += 1;
                } else {
                    if dist == 0 || dist > out.len() {
                        return Err(FwprepError::invalid(
                            "lzbitmap",
                            format!(
                                "invalid back-reference dist={dist} at out.len={}",
                                out.len()
                            ),
                        ));
                    }
                    let b = out[out.len() - dist];
                    out.push(b);
                }
                bmp >>= 1;
            }
        }

        pos += compressed_size;
    }

    Ok(out)
}

#[inline]
fn read_u24(buf: &[u8], off: usize) -> usize {
    (buf[off] as usize) | ((buf[off + 1] as usize) << 8) | ((buf[off + 2] as usize) << 16)
}
