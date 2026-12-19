use std::collections::VecDeque;
use std::io::{Read, Seek, SeekFrom};

use flate2::read::ZlibDecoder;
use plist::Value;

use crate::codec::lzfse::decompress_lzfse;
use crate::error::{FwprepError, Result};

pub const KOLY_MAGIC: &[u8; 4] = b"koly";
pub const MISH_MAGIC: &[u8; 4] = b"mish";
pub const SECTOR_SIZE: u64 = 512;

pub const CHUNK_ZERO_FILL: u32 = 0x0000_0000;
pub const CHUNK_RAW: u32 = 0x0000_0001;
pub const CHUNK_IGNORE: u32 = 0x0000_0002;
pub const CHUNK_ZLIB: u32 = 0x8000_0005;
pub const CHUNK_LZFSE: u32 = 0x8000_0007;
pub const CHUNK_COMMENT: u32 = 0x7FFF_FFFE;
pub const CHUNK_TERMINATOR: u32 = 0xFFFF_FFFF;

/// Apple APFS Partition Type GUID (7C3457EF-0000-11AA-AA11-00306543ECAC) in mixed-endian GPT layout.
pub const APFS_PARTITION_TYPE_GUID: [u8; 16] = [
    0xEF, 0x57, 0x34, 0x7C, 0x00, 0x00, 0xAA, 0x11, 0xAA, 0x11, 0x00, 0x30, 0x65, 0x43, 0xEC, 0xAC,
];

/// Abstract random-access block device (implemented by both raw disk images and UDIF DMGs).
pub trait BlockReader {
    fn total_len(&self) -> u64;
    fn read_at(&mut self, offset: u64, buf: &mut [u8]) -> Result<()>;

    fn read_vec(&mut self, offset: u64, len: usize) -> Result<Vec<u8>> {
        let mut buf = vec![0u8; len];
        self.read_at(offset, &mut buf)?;
        Ok(buf)
    }
}

/// Simple slice-backed block reader (for tests or raw extracted partitions).
pub struct SliceBlockReader<'a> {
    data: &'a [u8],
}

impl<'a> SliceBlockReader<'a> {
    pub fn new(data: &'a [u8]) -> Self {
        Self { data }
    }
}

impl BlockReader for SliceBlockReader<'_> {
    fn total_len(&self) -> u64 {
        self.data.len() as u64
    }

    fn read_at(&mut self, offset: u64, buf: &mut [u8]) -> Result<()> {
        let start = offset as usize;
        let end = start + buf.len();
        if end > self.data.len() {
            return Err(FwprepError::invalid(
                "block",
                format!("read out of bounds: {start}..{end} > {}", self.data.len()),
            ));
        }
        buf.copy_from_slice(&self.data[start..end]);
        Ok(())
    }
}

/// A window over a parent `BlockReader` corresponding to a partition (e.g. APFS container).
pub struct SubBlockReader<'a, B: BlockReader> {
    inner: &'a mut B,
    base_offset: u64,
    length: u64,
}

impl<'a, B: BlockReader> SubBlockReader<'a, B> {
    pub fn new(inner: &'a mut B, base_offset: u64, length: u64) -> Self {
        Self {
            inner,
            base_offset,
            length,
        }
    }
}

impl<B: BlockReader> BlockReader for SubBlockReader<'_, B> {
    fn total_len(&self) -> u64 {
        self.length
    }

    fn read_at(&mut self, offset: u64, buf: &mut [u8]) -> Result<()> {
        if offset.saturating_add(buf.len() as u64) > self.length {
            return Err(FwprepError::invalid(
                "sub-block",
                "partition read out of bounds",
            ));
        }
        self.inner.read_at(self.base_offset + offset, buf)
    }
}

#[derive(Debug, Clone)]
pub struct KolyHeader {
    pub data_fork_offset: u64,
    pub data_fork_length: u64,
    pub xml_offset: u64,
    pub xml_length: u64,
    pub sector_count: u64,
}

#[derive(Debug, Clone)]
pub struct BlkxChunk {
    pub entry_type: u32,
    pub sector_start: u64,
    pub sector_count: u64,
    pub compressed_offset: u64,
    pub compressed_length: u64,
}

#[derive(Debug, Clone)]
pub struct GptPartition {
    pub type_guid: [u8; 16],
    pub first_lba: u64,
    pub last_lba: u64,
    pub name: String,
}

impl GptPartition {
    pub fn byte_offset(&self) -> u64 {
        self.first_lba * SECTOR_SIZE
    }

    pub fn byte_length(&self) -> u64 {
        (self.last_lba.saturating_sub(self.first_lba) + 1) * SECTOR_SIZE
    }
}

/// Random-access UDIF DMG reader with LRU decompressed-chunk cache.
pub struct DmgReader<R: Read + Seek> {
    reader: R,
    pub koly: KolyHeader,
    chunks: Vec<BlkxChunk>,
    cache: VecDeque<(usize, Vec<u8>)>,
    cache_capacity: usize,
}

impl<R: Read + Seek> DmgReader<R> {
    pub fn open(mut reader: R) -> Result<Self> {
        let file_len = reader.seek(SeekFrom::End(0))?;
        if file_len < 512 {
            return Err(FwprepError::invalid(
                "dmg",
                "file smaller than 512-byte koly trailer",
            ));
        }
        reader.seek(SeekFrom::Start(file_len - 512))?;
        let mut trailer = [0u8; 512];
        reader.read_exact(&mut trailer)?;
        if &trailer[0..4] != KOLY_MAGIC {
            return Err(FwprepError::invalid("dmg", "missing koly magic at EOF-512"));
        }

        let data_fork_offset = u64::from_be_bytes(trailer[24..32].try_into().unwrap());
        let data_fork_length = u64::from_be_bytes(trailer[32..40].try_into().unwrap());
        let xml_offset = u64::from_be_bytes(trailer[216..224].try_into().unwrap());
        let xml_length = u64::from_be_bytes(trailer[224..232].try_into().unwrap());
        let sector_count = u64::from_be_bytes(trailer[492..500].try_into().unwrap());

        if xml_offset + xml_length > file_len {
            return Err(FwprepError::invalid(
                "dmg",
                "XML plist range exceeds file size",
            ));
        }

        reader.seek(SeekFrom::Start(xml_offset))?;
        let mut xml_bytes = vec![0u8; xml_length as usize];
        reader.read_exact(&mut xml_bytes)?;

        let plist_val = Value::from_reader(std::io::Cursor::new(&xml_bytes))?;
        let chunks = parse_blkx_chunks(&plist_val, data_fork_offset)?;

        Ok(Self {
            reader,
            koly: KolyHeader {
                data_fork_offset,
                data_fork_length,
                xml_offset,
                xml_length,
                sector_count,
            },
            chunks,
            cache: VecDeque::with_capacity(32),
            cache_capacity: 32,
        })
    }

    fn load_chunk(&mut self, chunk_idx: usize) -> Result<Vec<u8>> {
        if let Some(pos) = self.cache.iter().position(|(idx, _)| *idx == chunk_idx) {
            let entry = self.cache.remove(pos).unwrap();
            let data = entry.1.clone();
            self.cache.push_front(entry);
            return Ok(data);
        }

        let chunk = self.chunks[chunk_idx].clone();
        let expected_bytes = (chunk.sector_count * SECTOR_SIZE) as usize;
        let decoded = match chunk.entry_type {
            CHUNK_ZERO_FILL | CHUNK_IGNORE => vec![0u8; expected_bytes],
            CHUNK_RAW => {
                self.reader.seek(SeekFrom::Start(chunk.compressed_offset))?;
                let mut buf = vec![0u8; chunk.compressed_length as usize];
                self.reader.read_exact(&mut buf)?;
                buf
            }
            CHUNK_ZLIB => {
                self.reader.seek(SeekFrom::Start(chunk.compressed_offset))?;
                let mut comp = vec![0u8; chunk.compressed_length as usize];
                self.reader.read_exact(&mut comp)?;
                let mut dec = ZlibDecoder::new(comp.as_slice());
                let mut out = Vec::with_capacity(expected_bytes);
                dec.read_to_end(&mut out)?;
                out
            }
            CHUNK_LZFSE => {
                self.reader.seek(SeekFrom::Start(chunk.compressed_offset))?;
                let mut comp = vec![0u8; chunk.compressed_length as usize];
                self.reader.read_exact(&mut comp)?;
                decompress_lzfse(&comp)?
            }
            other => {
                return Err(FwprepError::unsupported(
                    "dmg",
                    format!("unsupported blkx chunk type 0x{other:08x}"),
                ));
            }
        };

        if self.cache.len() >= self.cache_capacity {
            self.cache.pop_back();
        }
        self.cache.push_front((chunk_idx, decoded.clone()));
        Ok(decoded)
    }
}

impl<R: Read + Seek> BlockReader for DmgReader<R> {
    fn total_len(&self) -> u64 {
        if self.koly.sector_count > 0 {
            self.koly.sector_count * SECTOR_SIZE
        } else {
            self.chunks
                .iter()
                .map(|c| (c.sector_start + c.sector_count) * SECTOR_SIZE)
                .max()
                .unwrap_or(0)
        }
    }

    fn read_at(&mut self, offset: u64, buf: &mut [u8]) -> Result<()> {
        let mut remaining = buf.len();
        let mut cur_off = offset;
        let mut dst_pos = 0usize;

        while remaining > 0 {
            let cur_sector = cur_off / SECTOR_SIZE;
            let idx = self.chunks.binary_search_by(|c| {
                if cur_sector < c.sector_start {
                    std::cmp::Ordering::Greater
                } else if cur_sector >= c.sector_start + c.sector_count {
                    std::cmp::Ordering::Less
                } else {
                    std::cmp::Ordering::Equal
                }
            });

            match idx {
                Ok(chunk_idx) => {
                    let chunk = &self.chunks[chunk_idx];
                    let chunk_byte_start = chunk.sector_start * SECTOR_SIZE;
                    let chunk_byte_end = (chunk.sector_start + chunk.sector_count) * SECTOR_SIZE;
                    let in_chunk_off = (cur_off - chunk_byte_start) as usize;
                    let avail = (chunk_byte_end - cur_off) as usize;
                    let to_copy = remaining.min(avail);

                    let data = self.load_chunk(chunk_idx)?;
                    if in_chunk_off + to_copy > data.len() {
                        // Zero-pad if a chunk decoded shorter than sector_count*512
                        let avail_in_data = data.len().saturating_sub(in_chunk_off);
                        let direct = to_copy.min(avail_in_data);
                        if direct > 0 {
                            buf[dst_pos..dst_pos + direct]
                                .copy_from_slice(&data[in_chunk_off..in_chunk_off + direct]);
                        }
                        if direct < to_copy {
                            buf[dst_pos + direct..dst_pos + to_copy].fill(0);
                        }
                    } else {
                        buf[dst_pos..dst_pos + to_copy]
                            .copy_from_slice(&data[in_chunk_off..in_chunk_off + to_copy]);
                    }
                    cur_off += to_copy as u64;
                    dst_pos += to_copy;
                    remaining -= to_copy;
                }
                Err(_) => {
                    // Sparse unmapped gap: zero-fill up to next sector boundary
                    let step = remaining.min((SECTOR_SIZE - (cur_off % SECTOR_SIZE)) as usize);
                    buf[dst_pos..dst_pos + step].fill(0);
                    cur_off += step as u64;
                    dst_pos += step;
                    remaining -= step;
                }
            }
        }
        Ok(())
    }
}

fn parse_blkx_chunks(plist_val: &Value, data_fork_offset: u64) -> Result<Vec<BlkxChunk>> {
    let rf = plist_val
        .as_dictionary()
        .and_then(|d| d.get("resource-fork"))
        .and_then(Value::as_dictionary)
        .ok_or_else(|| FwprepError::invalid("dmg", "missing resource-fork in XML plist"))?;

    let blkx_array = rf
        .get("blkx")
        .and_then(Value::as_array)
        .ok_or_else(|| FwprepError::invalid("dmg", "missing blkx array in resource-fork"))?;

    let mut all_chunks = Vec::new();
    for item in blkx_array {
        let Some(dict) = item.as_dictionary() else {
            continue;
        };
        let Some(raw) = dict.get("Data").and_then(Value::as_data) else {
            continue;
        };
        if raw.len() < 204 || &raw[0..4] != MISH_MAGIC {
            continue;
        }
        let sector_number = u64::from_be_bytes(raw[8..16].try_into().unwrap());
        let data_offset = u64::from_be_bytes(raw[24..32].try_into().unwrap());
        let block_count = u32::from_be_bytes(raw[200..204].try_into().unwrap()) as usize;

        for i in 0..block_count {
            let off = 204 + i * 40;
            if off + 40 > raw.len() {
                break;
            }
            let entry_type = u32::from_be_bytes(raw[off..off + 4].try_into().unwrap());
            if entry_type == CHUNK_TERMINATOR {
                break;
            }
            if entry_type == CHUNK_COMMENT {
                continue;
            }
            let sector_start =
                sector_number + u64::from_be_bytes(raw[off + 8..off + 16].try_into().unwrap());
            let sector_count = u64::from_be_bytes(raw[off + 16..off + 24].try_into().unwrap());
            let compressed_offset = data_fork_offset
                + data_offset
                + u64::from_be_bytes(raw[off + 24..off + 32].try_into().unwrap());
            let compressed_length = u64::from_be_bytes(raw[off + 32..off + 40].try_into().unwrap());
            if sector_count == 0 {
                continue;
            }
            all_chunks.push(BlkxChunk {
                entry_type,
                sector_start,
                sector_count,
                compressed_offset,
                compressed_length,
            });
        }
    }

    all_chunks.sort_by_key(|c| c.sector_start);
    Ok(all_chunks)
}

/// Parse GPT partition table at LBA 1 (byte offset 512) and return all active partitions.
pub fn parse_gpt_partitions<B: BlockReader>(reader: &mut B) -> Result<Vec<GptPartition>> {
    let hdr = reader.read_vec(SECTOR_SIZE, 92)?;
    if &hdr[0..8] != b"EFI PART" {
        return Err(FwprepError::invalid(
            "gpt",
            "missing EFI PART signature at LBA 1",
        ));
    }
    let part_entry_lba = u64::from_le_bytes(hdr[72..80].try_into().unwrap());
    let num_entries = u32::from_le_bytes(hdr[80..84].try_into().unwrap()) as usize;
    let entry_size = u32::from_le_bytes(hdr[84..88].try_into().unwrap()) as usize;
    if entry_size < 128 {
        return Err(FwprepError::invalid("gpt", "GPT entry_size < 128"));
    }

    let table_bytes = reader.read_vec(part_entry_lba * SECTOR_SIZE, num_entries * entry_size)?;
    let mut parts = Vec::new();
    for i in 0..num_entries {
        let e = &table_bytes[i * entry_size..(i + 1) * entry_size];
        let mut type_guid = [0u8; 16];
        type_guid.copy_from_slice(&e[0..16]);
        if type_guid == [0u8; 16] {
            continue;
        }
        let first_lba = u64::from_le_bytes(e[32..40].try_into().unwrap());
        let last_lba = u64::from_le_bytes(e[40..48].try_into().unwrap());
        let mut utf16 = Vec::new();
        for chunk in e[56..128].chunks_exact(2) {
            let unit = u16::from_le_bytes([chunk[0], chunk[1]]);
            if unit == 0 {
                break;
            }
            utf16.push(unit);
        }
        let name = String::from_utf16_lossy(&utf16);
        parts.push(GptPartition {
            type_guid,
            first_lba,
            last_lba,
            name,
        });
    }
    Ok(parts)
}

/// Find the APFS container partition inside a GPT disk (or return None if raw APFS without GPT).
pub fn find_apfs_partition<B: BlockReader>(reader: &mut B) -> Result<Option<GptPartition>> {
    // First check if byte offset 32 already contains NXSB (raw APFS image without GPT)
    if reader.total_len() >= 4096 {
        let probe = reader.read_vec(0, 64)?;
        if &probe[32..36] == b"NXSB" {
            return Ok(None);
        }
    }
    let parts = parse_gpt_partitions(reader)?;
    let apfs = parts
        .into_iter()
        .find(|p| p.type_guid == APFS_PARTITION_TYPE_GUID);
    Ok(apfs)
}

/// Build a synthetic UDIF DMG image from raw disk bytes using mixed Raw / Zlib / LZFSE chunks.
pub fn build_synthetic_dmg(raw_disk: &[u8]) -> Result<Vec<u8>> {
    use flate2::write::ZlibEncoder;
    use std::io::Write;

    // Pad to 512-byte sector boundary
    let total_sectors = (raw_disk.len() as u64).div_ceil(SECTOR_SIZE);
    let padded_len = (total_sectors * SECTOR_SIZE) as usize;
    let mut padded = vec![0u8; padded_len];
    padded[..raw_disk.len()].copy_from_slice(raw_disk);

    // Split into up to 3 chunks (Raw, Zlib, LZFSE) to exercise all decoders
    let chunk_sectors = (total_sectors / 3).max(1);
    let mut data_fork = Vec::new();
    let mut chunk_entries: Vec<(u32, u64, u64, u64, u64)> = Vec::new();

    let mut sec = 0u64;
    let mut idx = 0usize;
    while sec < total_sectors {
        let count = (total_sectors - sec).min(chunk_sectors);
        let slice = &padded[(sec * SECTOR_SIZE) as usize..((sec + count) * SECTOR_SIZE) as usize];
        let comp_off = data_fork.len() as u64;
        let (ctype, encoded) = match idx % 3 {
            0 => (CHUNK_RAW, slice.to_vec()),
            1 => {
                let mut enc = ZlibEncoder::new(Vec::new(), flate2::Compression::fast());
                enc.write_all(slice)?;
                (CHUNK_ZLIB, enc.finish()?)
            }
            _ => (CHUNK_LZFSE, crate::codec::lzfse::encode_lzfse_lzvn(slice)),
        };
        data_fork.extend_from_slice(&encoded);
        chunk_entries.push((ctype, sec, count, comp_off, encoded.len() as u64));
        sec += count;
        idx += 1;
    }

    // Build MISH table
    let mut mish = vec![0u8; 204 + (chunk_entries.len() + 1) * 40];
    mish[0..4].copy_from_slice(MISH_MAGIC);
    mish[4..8].copy_from_slice(&1u32.to_be_bytes());
    mish[8..16].copy_from_slice(&0u64.to_be_bytes()); // sector_number
    mish[16..24].copy_from_slice(&total_sectors.to_be_bytes());
    mish[24..32].copy_from_slice(&0u64.to_be_bytes()); // data_offset
    mish[200..204].copy_from_slice(&((chunk_entries.len() + 1) as u32).to_be_bytes());

    for (i, &(ctype, s_start, s_count, c_off, c_len)) in chunk_entries.iter().enumerate() {
        let off = 204 + i * 40;
        mish[off..off + 4].copy_from_slice(&ctype.to_be_bytes());
        mish[off + 8..off + 16].copy_from_slice(&s_start.to_be_bytes());
        mish[off + 16..off + 24].copy_from_slice(&s_count.to_be_bytes());
        mish[off + 24..off + 32].copy_from_slice(&c_off.to_be_bytes());
        mish[off + 32..off + 40].copy_from_slice(&c_len.to_be_bytes());
    }
    let term_off = 204 + chunk_entries.len() * 40;
    mish[term_off..term_off + 4].copy_from_slice(&CHUNK_TERMINATOR.to_be_bytes());

    let mut blkx_entry = plist::Dictionary::new();
    blkx_entry.insert("Name".into(), Value::String("Synthetic APFS".into()));
    blkx_entry.insert("Data".into(), Value::Data(mish));
    let mut rf = plist::Dictionary::new();
    rf.insert(
        "blkx".into(),
        Value::Array(vec![Value::Dictionary(blkx_entry)]),
    );
    let mut root = plist::Dictionary::new();
    root.insert("resource-fork".into(), Value::Dictionary(rf));

    let mut xml_bytes = Vec::new();
    plist::to_writer_xml(&mut xml_bytes, &Value::Dictionary(root))?;

    let xml_offset = data_fork.len() as u64;
    let xml_length = xml_bytes.len() as u64;

    let mut koly = [0u8; 512];
    koly[0..4].copy_from_slice(KOLY_MAGIC);
    koly[4..8].copy_from_slice(&4u32.to_be_bytes()); // version
    koly[8..12].copy_from_slice(&512u32.to_be_bytes()); // header size
    koly[24..32].copy_from_slice(&0u64.to_be_bytes()); // data_fork_offset
    koly[32..40].copy_from_slice(&(data_fork.len() as u64).to_be_bytes());
    koly[216..224].copy_from_slice(&xml_offset.to_be_bytes());
    koly[224..232].copy_from_slice(&xml_length.to_be_bytes());
    koly[492..500].copy_from_slice(&total_sectors.to_be_bytes());

    let mut dmg = Vec::with_capacity(data_fork.len() + xml_bytes.len() + 512);
    dmg.extend_from_slice(&data_fork);
    dmg.extend_from_slice(&xml_bytes);
    dmg.extend_from_slice(&koly);
    Ok(dmg)
}
