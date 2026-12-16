use std::collections::BTreeMap;
use std::io::Read;

use flate2::read::ZlibDecoder;

use crate::codec::lzfse::{decompress_lzfse, decompress_lzvn};
use crate::dmg::BlockReader;
use crate::error::{FwprepError, Result};

pub const NX_MAGIC: &[u8; 4] = b"NXSB";
pub const APFS_MAGIC: &[u8; 4] = b"APSB";

pub const OBJECT_TYPE_NX_SUPERBLOCK: u32 = 0x0000_0001;
pub const OBJECT_TYPE_BTREE: u32 = 0x0000_0002;
pub const OBJECT_TYPE_BTREE_NODE: u32 = 0x0000_0003;
pub const OBJECT_TYPE_OMAP: u32 = 0x0000_000B;
pub const OBJECT_TYPE_FS: u32 = 0x0000_000D;

pub const BTNODE_ROOT: u16 = 0x0001;
pub const BTNODE_LEAF: u16 = 0x0002;
pub const BTNODE_FIXED_KV_SIZE: u16 = 0x0004;

pub const APFS_TYPE_INODE: u8 = 0x3;
pub const APFS_TYPE_XATTR: u8 = 0x4;
pub const APFS_TYPE_FILE_EXTENT: u8 = 0x8;
pub const APFS_TYPE_DIR_REC: u8 = 0x9;

pub const XATTR_DATA_STREAM: u16 = 0x0001;
pub const XATTR_DATA_EMBEDDED: u16 = 0x0002;

pub const UF_COMPRESSED: u64 = 0x0000_0020;

pub const S_IFMT: u16 = 0o170000;
pub const S_IFDIR: u16 = 0o040000;
pub const S_IFREG: u16 = 0o100000;
pub const S_IFLNK: u16 = 0o120000;

pub const ROOT_DIR_INO_NUM: u64 = 2;

/// Compute APFS Fletcher-64 block checksum (over bytes `[8..block.len()]`).
pub fn fletcher64_checksum(block: &[u8]) -> u64 {
    let mut sum1: u64 = 0;
    let mut sum2: u64 = 0;
    const MOD: u64 = 0xFFFF_FFFF;

    for chunk in block[8..].chunks_exact(4) {
        let word = u32::from_le_bytes(chunk.try_into().unwrap()) as u64;
        sum1 = (sum1 + word) % MOD;
        sum2 = (sum2 + sum1) % MOD;
    }

    let check1 = MOD - ((sum1 + sum2) % MOD);
    let check2 = MOD - ((sum1 + check1) % MOD);
    (check2 << 32) | check1
}

/// Write a valid APFS Fletcher-64 checksum into `block[0..8]`.
pub fn stamp_fletcher64(block: &mut [u8]) {
    let cksum = fletcher64_checksum(block);
    block[0..8].copy_from_slice(&cksum.to_le_bytes());
}

/// Verify APFS block checksum.
pub fn verify_fletcher64(block: &[u8]) -> bool {
    if block.len() < 32 || block.len() % 4 != 0 {
        return false;
    }
    let stored = u64::from_le_bytes(block[0..8].try_into().unwrap());
    stored == fletcher64_checksum(block)
}

#[derive(Debug, Clone)]
pub struct ApfsNode {
    pub ino: u64,
    pub path: String,
    pub mode: u16,
    pub uid: u32,
    pub gid: u32,
    pub bsd_flags: u64,
    pub size: u64,
    pub symlink_target: Option<String>,
    pub data: Vec<u8>,
    pub xattrs: BTreeMap<String, Vec<u8>>,
}

impl ApfsNode {
    pub fn is_dir(&self) -> bool {
        (self.mode & S_IFMT) == S_IFDIR
    }

    pub fn is_symlink(&self) -> bool {
        (self.mode & S_IFMT) == S_IFLNK
    }

    pub fn is_file(&self) -> bool {
        (self.mode & S_IFMT) == S_IFREG
    }
}

#[derive(Debug, Clone)]
pub struct ApfsVolumeDump {
    pub volume_name: String,
    pub nodes: Vec<ApfsNode>,
}

#[derive(Debug, Clone)]
struct RawInode {
    private_id: u64,
    mode: u16,
    uid: u32,
    gid: u32,
    bsd_flags: u64,
    uncompressed_size: u64,
}

#[derive(Debug, Clone)]
struct RawDrec {
    parent_ino: u64,
    child_ino: u64,
    name: String,
}

#[derive(Debug, Clone)]
struct RawExtent {
    logical_addr: u64,
    length: u64,
    phys_block_num: u64,
}

#[derive(Debug, Clone)]
enum RawXattrData {
    Embedded(Vec<u8>),
    Stream { xattr_obj_id: u64, size: u64 },
}

#[derive(Debug, Clone)]
struct RawXattr {
    name: String,
    data: RawXattrData,
}

/// Read-only APFS container parser.
pub struct ApfsContainer<'a, B: BlockReader> {
    reader: &'a mut B,
    pub block_size: u32,
    pub omap_oid: u64,
    pub fs_oids: Vec<u64>,
    container_omap: BTreeMap<u64, u64>,
}

impl<'a, B: BlockReader> ApfsContainer<'a, B> {
    pub fn open(reader: &'a mut B) -> Result<Self> {
        let sb0 = reader.read_vec(0, 4096)?;
        if &sb0[32..36] != NX_MAGIC {
            return Err(FwprepError::invalid("apfs", "missing NXSB magic at block 0"));
        }
        let block_size = u32::from_le_bytes(sb0[36..40].try_into().unwrap());
        if block_size < 4096 || !block_size.is_power_of_two() {
            return Err(FwprepError::invalid(
                "apfs",
                format!("invalid APFS block_size {block_size}"),
            ));
        }
        let sb = if block_size == 4096 {
            sb0
        } else {
            reader.read_vec(0, block_size as usize)?
        };
        if !verify_fletcher64(&sb) {
            return Err(FwprepError::integrity(
                "apfs",
                "NXSB superblock Fletcher-64 checksum mismatch",
            ));
        }

        // nx_omap_oid at offset 160 (32-byte obj_phys + 4 magic + 4 block_size + 8 block_count + 24 features/flags + 16 uuid + 8 next_oid + 8 next_xid + 4 xp_desc_blocks + 4 xp_data_blocks + 8 xp_desc_base + 8 xp_data_base + 4 xp_desc_next + 4 xp_data_next + 4 xp_desc_index + 4 xp_desc_len + 4 xp_data_index + 4 xp_data_len + 8 spaceman_oid + 8 omap_oid)
        let omap_oid = u64::from_le_bytes(sb[160..168].try_into().unwrap());
        let max_fs = u32::from_le_bytes(sb[180..184].try_into().unwrap()).min(100) as usize;
        let mut fs_oids = Vec::new();
        for i in 0..max_fs {
            let off = 184 + i * 8;
            if off + 8 > sb.len() {
                break;
            }
            let oid = u64::from_le_bytes(sb[off..off + 8].try_into().unwrap());
            if oid != 0 {
                fs_oids.push(oid);
            }
        }

        let mut container = Self {
            reader,
            block_size,
            omap_oid,
            fs_oids,
            container_omap: BTreeMap::new(),
        };
        container.container_omap = container.read_omap(omap_oid)?;
        Ok(container)
    }

    fn read_block(&mut self, paddr: u64) -> Result<Vec<u8>> {
        let block = self
            .reader
            .read_vec(paddr * self.block_size as u64, self.block_size as usize)?;
        if !verify_fletcher64(&block) {
            return Err(FwprepError::integrity(
                "apfs",
                format!("Fletcher-64 checksum mismatch at physical block {paddr}"),
            ));
        }
        Ok(block)
    }

    fn read_omap(&mut self, omap_paddr: u64) -> Result<BTreeMap<u64, u64>> {
        let blk = self.read_block(omap_paddr)?;
        let tree_oid = u64::from_le_bytes(blk[48..56].try_into().unwrap());
        let mut map = BTreeMap::new();
        self.walk_omap_btree(tree_oid, &mut map)?;
        Ok(map)
    }

    fn walk_omap_btree(&mut self, node_paddr: u64, out: &mut BTreeMap<u64, u64>) -> Result<()> {
        let blk = self.read_block(node_paddr)?;
        let flags = u16::from_le_bytes(blk[32..34].try_into().unwrap());
        let nkeys = u32::from_le_bytes(blk[36..40].try_into().unwrap()) as usize;
        let toc_off = u16::from_le_bytes(blk[40..42].try_into().unwrap()) as usize;
        let toc_len = u16::from_le_bytes(blk[42..44].try_into().unwrap()) as usize;

        let is_leaf = (flags & BTNODE_LEAF) != 0;
        let is_fixed = (flags & BTNODE_FIXED_KV_SIZE) != 0;
        let key_area_start = 56 + toc_off + toc_len;
        let val_area_end = if (flags & BTNODE_ROOT) != 0 {
            self.block_size as usize - 40 // btree_info_t at end of root node
        } else {
            self.block_size as usize
        };

        for i in 0..nkeys {
            let (k_off, v_off) = if is_fixed {
                let entry_pos = 56 + toc_off + i * 4;
                let k = u16::from_le_bytes(blk[entry_pos..entry_pos + 2].try_into().unwrap()) as usize;
                let v = u16::from_le_bytes(blk[entry_pos + 2..entry_pos + 4].try_into().unwrap())
                    as usize;
                (k, v)
            } else {
                let entry_pos = 56 + toc_off + i * 8;
                let k = u16::from_le_bytes(blk[entry_pos..entry_pos + 2].try_into().unwrap()) as usize;
                let v = u16::from_le_bytes(blk[entry_pos + 4..entry_pos + 6].try_into().unwrap())
                    as usize;
                (k, v)
            };

            let key_pos = key_area_start + k_off;
            let val_pos = val_area_end - v_off;
            if is_leaf {
                let oid = u64::from_le_bytes(blk[key_pos..key_pos + 8].try_into().unwrap());
                // omap_val_t: ov_flags(u32), ov_size(u32), ov_paddr(u64)
                let paddr = u64::from_le_bytes(blk[val_pos + 8..val_pos + 16].try_into().unwrap());
                out.insert(oid, paddr);
            } else {
                let child_paddr = u64::from_le_bytes(blk[val_pos..val_pos + 8].try_into().unwrap());
                self.walk_omap_btree(child_paddr, out)?;
            }
        }
        Ok(())
    }

    /// Extract all files, directories, symlinks, xattrs, and decompressed `decmpfs` payloads
    /// from the first (or named) APFS volume in this container.
    pub fn extract_volume(&mut self, index: usize) -> Result<ApfsVolumeDump> {
        let vol_oid = *self
            .fs_oids
            .get(index)
            .ok_or_else(|| FwprepError::NotFound(format!("APFS volume index {index}")))?;
        let vol_paddr = *self
            .container_omap
            .get(&vol_oid)
            .ok_or_else(|| FwprepError::NotFound(format!("APFS volume OID {vol_oid} in omap")))?;

        let sb = self.read_block(vol_paddr)?;
        if &sb[32..36] != APFS_MAGIC {
            return Err(FwprepError::invalid("apfs", "missing APSB magic in volume superblock"));
        }

        // apfs_omap_oid at offset 128, apfs_root_tree_oid at offset 136
        let vol_omap_oid = u64::from_le_bytes(sb[128..136].try_into().unwrap());
        let root_tree_oid = u64::from_le_bytes(sb[136..144].try_into().unwrap());

        // apfs_volname is a 256-byte NUL-terminated string at offset 704
        let volume_name = if sb.len() >= 960 {
            let raw = &sb[704..960];
            let end = raw.iter().position(|&b| b == 0).unwrap_or(raw.len());
            String::from_utf8_lossy(&raw[..end]).to_string()
        } else {
            "APFS".to_string()
        };

        let vol_omap = self.read_omap(vol_omap_oid)?;

        let mut inodes: BTreeMap<u64, RawInode> = BTreeMap::new();
        let mut drecs: Vec<RawDrec> = Vec::new();
        let mut extents: BTreeMap<u64, Vec<RawExtent>> = BTreeMap::new();
        let mut xattrs: BTreeMap<u64, Vec<RawXattr>> = BTreeMap::new();

        self.walk_fs_btree(
            root_tree_oid,
            &vol_omap,
            &mut inodes,
            &mut drecs,
            &mut extents,
            &mut xattrs,
        )?;

        // Build directory hierarchy starting at ROOT_DIR_INO_NUM (2)
        let mut children_by_parent: BTreeMap<u64, Vec<(String, u64)>> = BTreeMap::new();
        for d in drecs {
            children_by_parent
                .entry(d.parent_ino)
                .or_default()
                .push((d.name, d.child_ino));
        }

        let mut nodes = Vec::new();
        self.collect_tree(
            ROOT_DIR_INO_NUM,
            "/",
            &inodes,
            &children_by_parent,
            &extents,
            &xattrs,
            &mut nodes,
        )?;

        Ok(ApfsVolumeDump { volume_name, nodes })
    }

    #[allow(clippy::too_many_arguments)]
    fn walk_fs_btree(
        &mut self,
        node_oid: u64,
        vol_omap: &BTreeMap<u64, u64>,
        inodes: &mut BTreeMap<u64, RawInode>,
        drecs: &mut Vec<RawDrec>,
        extents: &mut BTreeMap<u64, Vec<RawExtent>>,
        xattrs: &mut BTreeMap<u64, Vec<RawXattr>>,
    ) -> Result<()> {
        let paddr = vol_omap.get(&node_oid).copied().unwrap_or(node_oid);
        let blk = self.read_block(paddr)?;
        let flags = u16::from_le_bytes(blk[32..34].try_into().unwrap());
        let nkeys = u32::from_le_bytes(blk[36..40].try_into().unwrap()) as usize;
        let toc_off = u16::from_le_bytes(blk[40..42].try_into().unwrap()) as usize;
        let toc_len = u16::from_le_bytes(blk[42..44].try_into().unwrap()) as usize;

        let is_leaf = (flags & BTNODE_LEAF) != 0;
        let is_fixed = (flags & BTNODE_FIXED_KV_SIZE) != 0;
        let key_area_start = 56 + toc_off + toc_len;
        let val_area_end = if (flags & BTNODE_ROOT) != 0 {
            self.block_size as usize - 40
        } else {
            self.block_size as usize
        };

        for i in 0..nkeys {
            let (k_off, k_len, v_off, v_len) = if is_fixed {
                let p = 56 + toc_off + i * 4;
                let ko = u16::from_le_bytes(blk[p..p + 2].try_into().unwrap()) as usize;
                let vo = u16::from_le_bytes(blk[p + 2..p + 4].try_into().unwrap()) as usize;
                (ko, 0usize, vo, 0usize)
            } else {
                let p = 56 + toc_off + i * 8;
                let ko = u16::from_le_bytes(blk[p..p + 2].try_into().unwrap()) as usize;
                let kl = u16::from_le_bytes(blk[p + 2..p + 4].try_into().unwrap()) as usize;
                let vo = u16::from_le_bytes(blk[p + 4..p + 6].try_into().unwrap()) as usize;
                let vl = u16::from_le_bytes(blk[p + 6..p + 8].try_into().unwrap()) as usize;
                (ko, kl, vo, vl)
            };

            let key_pos = key_area_start + k_off;
            let val_pos = val_area_end - v_off;

            if !is_leaf {
                let child_oid = u64::from_le_bytes(blk[val_pos..val_pos + 8].try_into().unwrap());
                self.walk_fs_btree(child_oid, vol_omap, inodes, drecs, extents, xattrs)?;
                continue;
            }

            if key_pos + 8 > blk.len() {
                continue;
            }
            let obj_id_and_type = u64::from_le_bytes(blk[key_pos..key_pos + 8].try_into().unwrap());
            let obj_id = obj_id_and_type & 0x0FFF_FFFF_FFFF_FFFF;
            let rec_type = (obj_id_and_type >> 60) as u8;
            let key_slice = if k_len > 0 && key_pos + k_len <= blk.len() {
                &blk[key_pos..key_pos + k_len]
            } else {
                &blk[key_pos..]
            };
            let val_slice = if v_len > 0 && val_pos + v_len <= blk.len() {
                &blk[val_pos..val_pos + v_len]
            } else {
                &blk[val_pos..]
            };

            match rec_type {
                APFS_TYPE_INODE => {
                    if let Some(inode) = parse_inode(val_slice) {
                        inodes.insert(obj_id, inode);
                    }
                }
                APFS_TYPE_DIR_REC => {
                    if let Some(drec) = parse_drec(obj_id, key_slice, val_slice) {
                        drecs.push(drec);
                    }
                }
                APFS_TYPE_FILE_EXTENT => {
                    if let Some(ext) = parse_extent(key_slice, val_slice) {
                        extents.entry(obj_id).or_default().push(ext);
                    }
                }
                APFS_TYPE_XATTR => {
                    if let Some(xa) = parse_xattr(key_slice, val_slice) {
                        xattrs.entry(obj_id).or_default().push(xa);
                    }
                }
                _ => {}
            }
        }
        Ok(())
    }

    #[allow(clippy::too_many_arguments)]
    fn collect_tree(
        &mut self,
        ino: u64,
        path: &str,
        inodes: &BTreeMap<u64, RawInode>,
        children_by_parent: &BTreeMap<u64, Vec<(String, u64)>>,
        extents: &BTreeMap<u64, Vec<RawExtent>>,
        xattrs_map: &BTreeMap<u64, Vec<RawXattr>>,
        out: &mut Vec<ApfsNode>,
    ) -> Result<()> {
        let Some(inode) = inodes.get(&ino) else {
            return Ok(());
        };

        let mut xattrs = BTreeMap::new();
        if let Some(raw_list) = xattrs_map.get(&ino) {
            for xa in raw_list {
                let bytes = match &xa.data {
                    RawXattrData::Embedded(b) => b.clone(),
                    RawXattrData::Stream { xattr_obj_id, size } => {
                        self.read_extents(*xattr_obj_id, *size as usize, extents)?
                    }
                };
                xattrs.insert(xa.name.clone(), bytes);
            }
        }

        let mut symlink_target = None;
        let mut data = Vec::new();
        let mut final_size = inode.uncompressed_size;

        if (inode.mode & S_IFMT) == S_IFLNK {
            if let Some(sym_bytes) = xattrs.get("com.apple.fs.symlink") {
                let trimmed = sym_bytes
                    .strip_suffix(&[0])
                    .unwrap_or(sym_bytes.as_slice());
                symlink_target = Some(String::from_utf8_lossy(trimmed).to_string());
            }
        } else if (inode.mode & S_IFMT) == S_IFREG {
            if (inode.bsd_flags & UF_COMPRESSED) != 0
                && let Some(decmpfs_hdr) = xattrs.get("com.apple.decmpfs")
            {
                let rsrc_fork = xattrs.get("com.apple.ResourceFork").map(Vec::as_slice);
                data = decompress_decmpfs(decmpfs_hdr, rsrc_fork)?;
                final_size = data.len() as u64;
            } else {
                data = self.read_extents(
                    inode.private_id,
                    inode.uncompressed_size as usize,
                    extents,
                )?;
                final_size = data.len() as u64;
            }
        }

        out.push(ApfsNode {
            ino,
            path: path.to_string(),
            mode: inode.mode,
            uid: inode.uid,
            gid: inode.gid,
            bsd_flags: inode.bsd_flags,
            size: final_size,
            symlink_target,
            data,
            xattrs,
        });

        if (inode.mode & S_IFMT) == S_IFDIR
            && let Some(children) = children_by_parent.get(&ino)
        {
            for (name, child_ino) in children {
                let child_path = if path == "/" {
                    format!("/{name}")
                } else {
                    format!("{path}/{name}")
                };
                self.collect_tree(
                    *child_ino,
                    &child_path,
                    inodes,
                    children_by_parent,
                    extents,
                    xattrs_map,
                    out,
                )?;
            }
        }

        Ok(())
    }

    fn read_extents(
        &mut self,
        owner_id: u64,
        expected_size: usize,
        extents_map: &BTreeMap<u64, Vec<RawExtent>>,
    ) -> Result<Vec<u8>> {
        let Some(list) = extents_map.get(&owner_id) else {
            return Ok(vec![0u8; expected_size]);
        };
        let mut sorted = list.clone();
        sorted.sort_by_key(|e| e.logical_addr);

        let total_len = if expected_size > 0 {
            expected_size
        } else {
            sorted
                .iter()
                .map(|e| (e.logical_addr + e.length) as usize)
                .max()
                .unwrap_or(0)
        };

        let mut out = vec![0u8; total_len];
        for ext in sorted {
            if ext.phys_block_num == 0 {
                continue; // sparse zero extent
            }
            let raw = self.reader.read_vec(
                ext.phys_block_num * self.block_size as u64,
                ext.length as usize,
            )?;
            let start = ext.logical_addr as usize;
            if start < out.len() {
                let copy_len = raw.len().min(out.len() - start);
                out[start..start + copy_len].copy_from_slice(&raw[..copy_len]);
            }
        }
        Ok(out)
    }
}

fn parse_inode(val: &[u8]) -> Option<RawInode> {
    // j_inode_val_t minimum fixed size is 92 bytes
    if val.len() < 92 {
        return None;
    }
    let private_id = u64::from_le_bytes(val[8..16].try_into().unwrap());
    let bsd_flags = u64::from_le_bytes(val[56..64].try_into().unwrap());
    let uid = u32::from_le_bytes(val[64..68].try_into().unwrap());
    let gid = u32::from_le_bytes(val[68..72].try_into().unwrap());
    let mode = u16::from_le_bytes(val[72..74].try_into().unwrap());
    let uncompressed_size = u64::from_le_bytes(val[84..92].try_into().unwrap());

    // Also inspect xfields for INO_EXT_TYPE_DSTREAM (type 8) if uncompressed_size == 0
    let mut final_size = uncompressed_size;
    if final_size == 0 && val.len() >= 96 {
        let xf_num = u16::from_le_bytes(val[92..94].try_into().unwrap()) as usize;
        let mut hdr_pos = 96usize;
        let mut data_pos = (96 + xf_num * 4 + 7) & !7;
        for _ in 0..xf_num {
            if hdr_pos + 4 > val.len() {
                break;
            }
            let x_type = val[hdr_pos];
            let x_size = u16::from_le_bytes(val[hdr_pos + 2..hdr_pos + 4].try_into().unwrap()) as usize;
            hdr_pos += 4;
            if x_type == 8 && data_pos + 8 <= val.len() {
                final_size = u64::from_le_bytes(val[data_pos..data_pos + 8].try_into().unwrap());
            }
            data_pos = (data_pos + x_size + 7) & !7;
        }
    }

    Some(RawInode {
        private_id,
        mode,
        uid,
        gid,
        bsd_flags,
        uncompressed_size: final_size,
    })
}

fn parse_drec(parent_ino: u64, key: &[u8], val: &[u8]) -> Option<RawDrec> {
    if key.len() < 12 || val.len() < 8 {
        return None;
    }
    let name_len_and_hash = u32::from_le_bytes(key[8..12].try_into().unwrap());
    let name_len = (name_len_and_hash & 0x0000_03FF) as usize;
    let name_bytes = if 12 + name_len <= key.len() {
        &key[12..12 + name_len]
    } else {
        &key[12..]
    };
    let trimmed = name_bytes
        .strip_suffix(&[0])
        .unwrap_or(name_bytes);
    let name = String::from_utf8_lossy(trimmed).to_string();
    let child_ino = u64::from_le_bytes(val[0..8].try_into().unwrap());

    Some(RawDrec {
        parent_ino,
        child_ino,
        name,
    })
}

fn parse_extent(key: &[u8], val: &[u8]) -> Option<RawExtent> {
    if key.len() < 16 || val.len() < 16 {
        return None;
    }
    let logical_addr = u64::from_le_bytes(key[8..16].try_into().unwrap());
    let len_and_flags = u64::from_le_bytes(val[0..8].try_into().unwrap());
    let length = len_and_flags & 0x00FF_FFFF_FFFF_FFFF;
    let phys_block_num = u64::from_le_bytes(val[8..16].try_into().unwrap());
    Some(RawExtent {
        logical_addr,
        length,
        phys_block_num,
    })
}

fn parse_xattr(key: &[u8], val: &[u8]) -> Option<RawXattr> {
    if key.len() < 10 || val.len() < 4 {
        return None;
    }
    let name_len = u16::from_le_bytes(key[8..10].try_into().unwrap()) as usize;
    if 10 + name_len > key.len() {
        return None;
    }
    let raw_name = &key[10..10 + name_len];
    let trimmed = raw_name.strip_suffix(&[0]).unwrap_or(raw_name);
    let name = String::from_utf8_lossy(trimmed).to_string();

    let flags = u16::from_le_bytes(val[0..2].try_into().unwrap());
    let dlen = u16::from_le_bytes(val[2..4].try_into().unwrap()) as usize;
    if (flags & XATTR_DATA_EMBEDDED) != 0 {
        let end = (4 + dlen).min(val.len());
        Some(RawXattr {
            name,
            data: RawXattrData::Embedded(val[4..end].to_vec()),
        })
    } else if (flags & XATTR_DATA_STREAM) != 0 && val.len() >= 20 {
        let xattr_obj_id = u64::from_le_bytes(val[4..12].try_into().unwrap());
        let size = u64::from_le_bytes(val[12..20].try_into().unwrap());
        Some(RawXattr {
            name,
            data: RawXattrData::Stream { xattr_obj_id, size },
        })
    } else {
        None
    }
}

/// Decompress Apple `com.apple.decmpfs` transparent compressed files.
/// Supports types 3/4 (Zlib), 7/8 (LZVN), and 11/12 (LZFSE).
pub fn decompress_decmpfs(header: &[u8], resource_fork: Option<&[u8]>) -> Result<Vec<u8>> {
    if header.len() < 16 || &header[0..4] != b"fpmc" {
        return Err(FwprepError::invalid(
            "decmpfs",
            "missing 'fpmc' (0x636d7066 LE) magic",
        ));
    }
    let comp_type = u32::from_le_bytes(header[4..8].try_into().unwrap());
    let uncompressed_size = u64::from_le_bytes(header[8..16].try_into().unwrap()) as usize;
    let inline_data = &header[16..];

    match comp_type {
        // Type 3: Zlib inline
        3 => {
            if inline_data.first() == Some(&0xFF) {
                Ok(inline_data[1..].to_vec())
            } else {
                let mut dec = ZlibDecoder::new(inline_data);
                let mut out = Vec::with_capacity(uncompressed_size);
                dec.read_to_end(&mut out)?;
                Ok(out)
            }
        }
        // Type 4: Zlib in ResourceFork
        4 => {
            let rf = resource_fork.ok_or_else(|| {
                FwprepError::NotFound("decmpfs type 4 requires com.apple.ResourceFork".into())
            })?;
            decompress_resource_fork_chunks(rf, uncompressed_size, |chunk, _| {
                if chunk.first() == Some(&0xFF) {
                    Ok(chunk[1..].to_vec())
                } else {
                    let mut dec = ZlibDecoder::new(chunk);
                    let mut out = Vec::new();
                    dec.read_to_end(&mut out)?;
                    Ok(out)
                }
            })
        }
        // Type 7: LZVN inline
        7 => {
            if inline_data.first() == Some(&0x06) {
                Ok(inline_data[1..].to_vec())
            } else {
                decompress_lzvn(inline_data, Some(uncompressed_size))
            }
        }
        // Type 8: LZVN in ResourceFork
        8 => {
            let rf = resource_fork.ok_or_else(|| {
                FwprepError::NotFound("decmpfs type 8 requires com.apple.ResourceFork".into())
            })?;
            decompress_lzvn_rsrc_fork(rf, uncompressed_size)
        }
        // Type 11: LZFSE inline
        11 => {
            if inline_data.first() == Some(&0xFF) {
                Ok(inline_data[1..].to_vec())
            } else {
                decompress_lzfse(inline_data)
            }
        }
        // Type 12: LZFSE in ResourceFork
        12 => {
            let rf = resource_fork.ok_or_else(|| {
                FwprepError::NotFound("decmpfs type 12 requires com.apple.ResourceFork".into())
            })?;
            if rf.len() >= 4 && (&rf[0..4] == b"bvx2" || &rf[0..4] == b"bvx1" || &rf[0..4] == b"bvx-" || &rf[0..4] == b"bvxn") {
                decompress_lzfse(rf)
            } else {
                decompress_resource_fork_chunks(rf, uncompressed_size, |chunk, _| {
                    if chunk.first() == Some(&0xFF) {
                        Ok(chunk[1..].to_vec())
                    } else {
                        decompress_lzfse(chunk)
                    }
                })
            }
        }
        other => Err(FwprepError::unsupported(
            "decmpfs",
            format!("unsupported decmpfs compression type {other}"),
        )),
    }
}

fn decompress_resource_fork_chunks<F>(
    rf: &[u8],
    uncompressed_size: usize,
    decode_chunk: F,
) -> Result<Vec<u8>>
where
    F: Fn(&[u8], usize) -> Result<Vec<u8>>,
{
    if rf.len() < 16 {
        return Err(FwprepError::invalid("decmpfs", "truncated resource fork header"));
    }
    let data_off = u32::from_be_bytes(rf[0..4].try_into().unwrap()) as usize;
    if data_off + 8 > rf.len() {
        return Err(FwprepError::invalid("decmpfs", "resource fork data_off out of bounds"));
    }
    // At data_off: 4-byte BE resource length, then 4-byte LE chunk count, then (offset_le, size_le) pairs
    let table_start = data_off + 4;
    let num_chunks = u32::from_le_bytes(rf[table_start..table_start + 4].try_into().unwrap()) as usize;
    let mut out = Vec::with_capacity(uncompressed_size);
    for i in 0..num_chunks {
        let entry = table_start + 4 + i * 8;
        if entry + 8 > rf.len() {
            return Err(FwprepError::invalid("decmpfs", "truncated resource fork chunk table"));
        }
        let c_off = u32::from_le_bytes(rf[entry..entry + 4].try_into().unwrap()) as usize;
        let c_len = u32::from_le_bytes(rf[entry + 4..entry + 8].try_into().unwrap()) as usize;
        let abs_start = table_start + c_off;
        if abs_start + c_len > rf.len() {
            return Err(FwprepError::invalid("decmpfs", "resource fork chunk out of bounds"));
        }
        let dec = decode_chunk(&rf[abs_start..abs_start + c_len], uncompressed_size - out.len())?;
        out.extend_from_slice(&dec);
    }
    Ok(out)
}

fn decompress_lzvn_rsrc_fork(rf: &[u8], uncompressed_size: usize) -> Result<Vec<u8>> {
    if rf.len() < 8 {
        return Err(FwprepError::invalid("decmpfs", "truncated LZVN resource fork"));
    }
    let first_off = u32::from_le_bytes(rf[0..4].try_into().unwrap()) as usize;
    let num_chunks = first_off / 4;
    if num_chunks == 0 || first_off > rf.len() {
        return Err(FwprepError::invalid("decmpfs", "invalid LZVN chunk offset table"));
    }
    let mut out = Vec::with_capacity(uncompressed_size);
    for i in 0..num_chunks {
        let start = u32::from_le_bytes(rf[i * 4..i * 4 + 4].try_into().unwrap()) as usize;
        let end = if i + 1 < num_chunks {
            u32::from_le_bytes(rf[(i + 1) * 4..(i + 1) * 4 + 4].try_into().unwrap()) as usize
        } else {
            rf.len()
        };
        if start > end || end > rf.len() {
            return Err(FwprepError::invalid("decmpfs", "invalid LZVN chunk slice"));
        }
        let chunk = &rf[start..end];
        let remaining = uncompressed_size.saturating_sub(out.len()).min(65536);
        if chunk.first() == Some(&0x06) {
            out.extend_from_slice(&chunk[1..]);
        } else {
            let dec = decompress_lzvn(chunk, Some(remaining))?;
            out.extend_from_slice(&dec);
        }
    }
    Ok(out)
}
