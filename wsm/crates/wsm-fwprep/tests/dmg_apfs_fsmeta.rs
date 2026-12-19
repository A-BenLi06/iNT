use std::io::Cursor;

use wsm_fwprep::apfs::{
    APFS_MAGIC, APFS_TYPE_DIR_REC, APFS_TYPE_FILE_EXTENT, APFS_TYPE_INODE, APFS_TYPE_XATTR,
    BTNODE_FIXED_KV_SIZE, BTNODE_LEAF, BTNODE_ROOT, NX_MAGIC, ROOT_DIR_INO_NUM, S_IFDIR, S_IFLNK,
    S_IFREG, UF_COMPRESSED, XATTR_DATA_EMBEDDED, stamp_fletcher64,
};
use wsm_fwprep::codec::lzfse::encode_lzfse_lzvn;
use wsm_fwprep::dmg::{APFS_PARTITION_TYPE_GUID, DmgReader, SECTOR_SIZE, build_synthetic_dmg};
use wsm_fwprep::extract_nodes_from_block_reader;
use wsm_fwprep::fsmeta::{FsMetaIndex, FsMetaView, materialize_rootfs};

const BLK: usize = 4096;

/// Construct a minimal valid APFS container image with:
/// - `/` (dir, ino 2)
/// - `/Foo.txt` (regular file, extent data)
/// - `/foo.txt` (regular file, case-collision with `/Foo.txt`, extent data)
/// - `/compressed.bin` (`UF_COMPRESSED` + `com.apple.decmpfs` type 11 LZFSE inline)
/// - `/link_to_foo` (symlink -> `/Foo.txt`)
fn build_synthetic_apfs_container() -> Vec<u8> {
    // Blocks:
    // 0: NXSB superblock
    // 1: Container OMAP phys
    // 2: Container OMAP B-Tree root leaf (maps vol_oid=100 -> paddr=3)
    // 3: APSB volume superblock (vol_omap=4, root_tree=6)
    // 4: Volume OMAP phys
    // 5: Volume OMAP B-Tree root leaf (maps root_tree_oid=6 -> paddr=6)
    // 6: FS B-Tree root leaf (all inodes, drecs, extents, xattrs)
    // 7: File data block for /Foo.txt
    // 8: File data block for /foo.txt
    let mut img = vec![0u8; BLK * 9];

    // Block 0: NXSB
    {
        let b = &mut img[0..BLK];
        b[32..36].copy_from_slice(NX_MAGIC);
        b[36..40].copy_from_slice(&(BLK as u32).to_le_bytes());
        b[40..48].copy_from_slice(&9u64.to_le_bytes());
        b[160..168].copy_from_slice(&1u64.to_le_bytes()); // nx_omap_oid = block 1
        b[180..184].copy_from_slice(&1u32.to_le_bytes()); // nx_max_file_systems = 1
        b[184..192].copy_from_slice(&100u64.to_le_bytes()); // fs_oid[0] = 100
        stamp_fletcher64(b);
    }

    // Block 1: Container OMAP
    {
        let b = &mut img[BLK..BLK * 2];
        b[48..56].copy_from_slice(&2u64.to_le_bytes()); // om_tree_oid = block 2
        stamp_fletcher64(b);
    }

    // Block 2: Container OMAP B-Tree (fixed KV leaf, 1 entry: oid 100 -> paddr 3)
    write_omap_leaf(&mut img[BLK * 2..BLK * 3], &[(100, 3)]);

    // Block 3: APSB Volume Superblock
    {
        let b = &mut img[BLK * 3..BLK * 4];
        b[32..36].copy_from_slice(APFS_MAGIC);
        b[128..136].copy_from_slice(&4u64.to_le_bytes()); // apfs_omap_oid = block 4
        b[136..144].copy_from_slice(&6u64.to_le_bytes()); // apfs_root_tree_oid = oid 6
        b[704..710].copy_from_slice(b"System");
        stamp_fletcher64(b);
    }

    // Block 4: Volume OMAP
    {
        let b = &mut img[BLK * 4..BLK * 5];
        b[48..56].copy_from_slice(&5u64.to_le_bytes()); // om_tree_oid = block 5
        stamp_fletcher64(b);
    }

    // Block 5: Volume OMAP B-Tree (oid 6 -> paddr 6)
    write_omap_leaf(&mut img[BLK * 5..BLK * 6], &[(6, 6)]);

    // Block 7 & 8: File contents
    let foo_upper_content = b"UPPERCASE Foo.txt content!";
    img[BLK * 7..BLK * 7 + foo_upper_content.len()].copy_from_slice(foo_upper_content);

    let foo_lower_content = b"lowercase foo.txt content!";
    img[BLK * 8..BLK * 8 + foo_lower_content.len()].copy_from_slice(foo_lower_content);

    // Build decmpfs LZFSE payload for /compressed.bin
    let comp_raw = b"Transparently compressed APFS decmpfs LZFSE file content!";
    let comp_lzfse = encode_lzfse_lzvn(comp_raw);
    let mut decmpfs_val = Vec::new();
    decmpfs_val.extend_from_slice(b"fpmc");
    decmpfs_val.extend_from_slice(&11u32.to_le_bytes()); // type 11 = LZFSE inline
    decmpfs_val.extend_from_slice(&(comp_raw.len() as u64).to_le_bytes());
    decmpfs_val.extend_from_slice(&comp_lzfse);

    // Block 6: FS B-Tree variable-size KV leaf
    let mut records: Vec<(Vec<u8>, Vec<u8>)> = Vec::new();

    // Inode 2: root directory
    records.push((
        make_fs_key(APFS_TYPE_INODE, ROOT_DIR_INO_NUM, &[]),
        make_inode_val(ROOT_DIR_INO_NUM, S_IFDIR | 0o755, 0, 0, 0, 0),
    ));

    // Inode 10: /Foo.txt
    records.push((
        make_fs_key(APFS_TYPE_INODE, 10, &[]),
        make_inode_val(10, S_IFREG | 0o644, 0, 0, 0, foo_upper_content.len() as u64),
    ));
    records.push((
        make_drec_key(ROOT_DIR_INO_NUM, "Foo.txt"),
        10u64.to_le_bytes().to_vec(),
    ));
    records.push((make_extent_key(10, 0), make_extent_val(BLK as u64, 7)));

    // Inode 11: /foo.txt (case collision!)
    records.push((
        make_fs_key(APFS_TYPE_INODE, 11, &[]),
        make_inode_val(
            11,
            S_IFREG | 0o600,
            501,
            20,
            0,
            foo_lower_content.len() as u64,
        ),
    ));
    records.push((
        make_drec_key(ROOT_DIR_INO_NUM, "foo.txt"),
        11u64.to_le_bytes().to_vec(),
    ));
    records.push((make_extent_key(11, 0), make_extent_val(BLK as u64, 8)));

    // Inode 12: /compressed.bin (UF_COMPRESSED + com.apple.decmpfs)
    records.push((
        make_fs_key(APFS_TYPE_INODE, 12, &[]),
        make_inode_val(
            12,
            S_IFREG | 0o755,
            0,
            0,
            UF_COMPRESSED,
            comp_raw.len() as u64,
        ),
    ));
    records.push((
        make_drec_key(ROOT_DIR_INO_NUM, "compressed.bin"),
        12u64.to_le_bytes().to_vec(),
    ));
    records.push((
        make_xattr_key(12, "com.apple.decmpfs"),
        make_xattr_embedded_val(&decmpfs_val),
    ));

    // Inode 13: /link_to_foo (symlink -> /Foo.txt)
    records.push((
        make_fs_key(APFS_TYPE_INODE, 13, &[]),
        make_inode_val(13, S_IFLNK | 0o777, 0, 0, 0, 8),
    ));
    records.push((
        make_drec_key(ROOT_DIR_INO_NUM, "link_to_foo"),
        13u64.to_le_bytes().to_vec(),
    ));
    records.push((
        make_xattr_key(13, "com.apple.fs.symlink"),
        make_xattr_embedded_val(b"/Foo.txt\0"),
    ));

    write_var_leaf(&mut img[BLK * 6..BLK * 7], &records);
    img
}

fn write_omap_leaf(blk: &mut [u8], entries: &[(u64, u64)]) {
    let flags: u16 = BTNODE_ROOT | BTNODE_LEAF | BTNODE_FIXED_KV_SIZE;
    blk[32..34].copy_from_slice(&flags.to_le_bytes());
    blk[36..40].copy_from_slice(&(entries.len() as u32).to_le_bytes());
    let toc_len = (entries.len() * 4) as u16;
    blk[40..42].copy_from_slice(&0u16.to_le_bytes()); // toc_off
    blk[42..44].copy_from_slice(&toc_len.to_le_bytes());

    let key_area = 56 + toc_len as usize;
    let val_end = BLK - 40;
    for (i, &(oid, paddr)) in entries.iter().enumerate() {
        let k_off = (i * 16) as u16;
        let v_off = ((i + 1) * 16) as u16;
        let toc_pos = 56 + i * 4;
        blk[toc_pos..toc_pos + 2].copy_from_slice(&k_off.to_le_bytes());
        blk[toc_pos + 2..toc_pos + 4].copy_from_slice(&v_off.to_le_bytes());

        let kp = key_area + k_off as usize;
        blk[kp..kp + 8].copy_from_slice(&oid.to_le_bytes());
        let vp = val_end - v_off as usize;
        blk[vp + 8..vp + 16].copy_from_slice(&paddr.to_le_bytes());
    }
    stamp_fletcher64(blk);
}

fn write_var_leaf(blk: &mut [u8], records: &[(Vec<u8>, Vec<u8>)]) {
    let flags: u16 = BTNODE_ROOT | BTNODE_LEAF;
    blk[32..34].copy_from_slice(&flags.to_le_bytes());
    blk[36..40].copy_from_slice(&(records.len() as u32).to_le_bytes());
    let toc_len = (records.len() * 8) as u16;
    blk[40..42].copy_from_slice(&0u16.to_le_bytes());
    blk[42..44].copy_from_slice(&toc_len.to_le_bytes());

    let key_area = 56 + toc_len as usize;
    let val_end = BLK - 40;
    let mut k_cursor = 0usize;
    let mut v_cursor = 0usize;

    for (i, (k, v)) in records.iter().enumerate() {
        v_cursor += v.len();
        let toc_pos = 56 + i * 8;
        blk[toc_pos..toc_pos + 2].copy_from_slice(&(k_cursor as u16).to_le_bytes());
        blk[toc_pos + 2..toc_pos + 4].copy_from_slice(&(k.len() as u16).to_le_bytes());
        blk[toc_pos + 4..toc_pos + 6].copy_from_slice(&(v_cursor as u16).to_le_bytes());
        blk[toc_pos + 6..toc_pos + 8].copy_from_slice(&(v.len() as u16).to_le_bytes());

        blk[key_area + k_cursor..key_area + k_cursor + k.len()].copy_from_slice(k);
        blk[val_end - v_cursor..val_end - v_cursor + v.len()].copy_from_slice(v);
        k_cursor += k.len();
    }
    stamp_fletcher64(blk);
}

fn make_fs_key(rec_type: u8, obj_id: u64, extra: &[u8]) -> Vec<u8> {
    let mut k = Vec::with_capacity(8 + extra.len());
    let id_type = ((rec_type as u64) << 60) | (obj_id & 0x0FFF_FFFF_FFFF_FFFF);
    k.extend_from_slice(&id_type.to_le_bytes());
    k.extend_from_slice(extra);
    k
}

fn make_inode_val(
    private_id: u64,
    mode: u16,
    uid: u32,
    gid: u32,
    bsd_flags: u64,
    size: u64,
) -> Vec<u8> {
    let mut v = vec![0u8; 92];
    v[8..16].copy_from_slice(&private_id.to_le_bytes());
    v[56..64].copy_from_slice(&bsd_flags.to_le_bytes());
    v[64..68].copy_from_slice(&uid.to_le_bytes());
    v[68..72].copy_from_slice(&gid.to_le_bytes());
    v[72..74].copy_from_slice(&mode.to_le_bytes());
    v[84..92].copy_from_slice(&size.to_le_bytes());
    v
}

fn make_drec_key(parent_ino: u64, name: &str) -> Vec<u8> {
    let mut extra = Vec::new();
    let len_with_nul = (name.len() + 1) as u32;
    extra.extend_from_slice(&len_with_nul.to_le_bytes());
    extra.extend_from_slice(name.as_bytes());
    extra.push(0);
    make_fs_key(APFS_TYPE_DIR_REC, parent_ino, &extra)
}

fn make_extent_key(owner_id: u64, logical_addr: u64) -> Vec<u8> {
    make_fs_key(APFS_TYPE_FILE_EXTENT, owner_id, &logical_addr.to_le_bytes())
}

fn make_extent_val(length: u64, phys_block_num: u64) -> Vec<u8> {
    let mut v = Vec::with_capacity(16);
    v.extend_from_slice(&length.to_le_bytes());
    v.extend_from_slice(&phys_block_num.to_le_bytes());
    v
}

fn make_xattr_key(owner_ino: u64, name: &str) -> Vec<u8> {
    let mut extra = Vec::new();
    let len_with_nul = (name.len() + 1) as u16;
    extra.extend_from_slice(&len_with_nul.to_le_bytes());
    extra.extend_from_slice(name.as_bytes());
    extra.push(0);
    make_fs_key(APFS_TYPE_XATTR, owner_ino, &extra)
}

fn make_xattr_embedded_val(data: &[u8]) -> Vec<u8> {
    let mut v = Vec::with_capacity(4 + data.len());
    v.extend_from_slice(&XATTR_DATA_EMBEDDED.to_le_bytes());
    v.extend_from_slice(&(data.len() as u16).to_le_bytes());
    v.extend_from_slice(data);
    v
}

fn wrap_in_gpt_disk(apfs_img: &[u8]) -> Vec<u8> {
    // LBA 0: protective MBR, LBA 1: GPT header, LBA 2..33: partition entries, LBA 34..: APFS partition
    let part_start_lba: u64 = 34;
    let part_sectors = (apfs_img.len() as u64).div_ceil(SECTOR_SIZE);
    let total_sectors = part_start_lba + part_sectors + 2;
    let mut disk = vec![0u8; (total_sectors * SECTOR_SIZE) as usize];

    // GPT Header at LBA 1
    let hdr = &mut disk[SECTOR_SIZE as usize..(SECTOR_SIZE * 2) as usize];
    hdr[0..8].copy_from_slice(b"EFI PART");
    hdr[72..80].copy_from_slice(&2u64.to_le_bytes()); // partition_entry_lba = 2
    hdr[80..84].copy_from_slice(&4u32.to_le_bytes()); // num_partition_entries = 4
    hdr[84..88].copy_from_slice(&128u32.to_le_bytes()); // entry_size = 128

    // Partition Entry 0 at LBA 2
    let ent = &mut disk[(SECTOR_SIZE * 2) as usize..(SECTOR_SIZE * 2 + 128) as usize];
    ent[0..16].copy_from_slice(&APFS_PARTITION_TYPE_GUID);
    ent[32..40].copy_from_slice(&part_start_lba.to_le_bytes());
    ent[40..48].copy_from_slice(&(part_start_lba + part_sectors - 1).to_le_bytes());

    let apfs_off = (part_start_lba * SECTOR_SIZE) as usize;
    disk[apfs_off..apfs_off + apfs_img.len()].copy_from_slice(apfs_img);
    disk
}

#[test]
fn dmg_gpt_apfs_decmpfs_and_case_collision_fsmeta() {
    let apfs_img = build_synthetic_apfs_container();
    let gpt_disk = wrap_in_gpt_disk(&apfs_img);
    let dmg_bytes = build_synthetic_dmg(&gpt_disk).expect("build synthetic UDIF DMG");

    let mut dmg = DmgReader::open(Cursor::new(dmg_bytes)).expect("open UDIF DMG");
    let nodes = extract_nodes_from_block_reader(&mut dmg).expect("extract APFS nodes");

    let tmp = tempfile::tempdir().unwrap();
    let rootfs_dir = tmp.path().join("rootfs");
    let (idx, stats) = materialize_rootfs(&nodes, &[], &rootfs_dir).expect("materialize rootfs");
    assert_eq!(stats.files, 3);
    assert_eq!(stats.symlinks, 1);
    assert!(
        stats.remapped_host_names >= 1,
        "case collision must remap one filename"
    );

    let fsmeta_path = tmp.path().join("fsmeta.bin");
    idx.write_to_file(&fsmeta_path).unwrap();
    let loaded = FsMetaIndex::read_from_file(&fsmeta_path).unwrap();
    let bytes = std::fs::read(&fsmeta_path).unwrap();
    let view = FsMetaView::new(&bytes).unwrap();
    assert_eq!(view.len(), loaded.entries.len());
    for (i, entry) in loaded.entries.iter().enumerate() {
        assert_eq!(view.path(i), Some(entry.guest_path.as_str()));
        assert_eq!(view.lookup(&entry.guest_path), Some(entry));
    }
    assert!(view.lookup("/missing").is_none());
    for end in 0..bytes.len() {
        assert!(FsMetaView::new(&bytes[..end]).is_err());
        assert!(FsMetaIndex::from_bytes(&bytes[..end]).is_err());
    }

    // Verify /Foo.txt and /foo.txt both exist with distinct host files and exact contents
    let e_upper = loaded.lookup("/Foo.txt").expect("/Foo.txt in fsmeta");
    let e_lower = loaded.lookup("/foo.txt").expect("/foo.txt in fsmeta");
    assert_ne!(
        e_upper.host_rel_path.to_ascii_lowercase(),
        e_lower.host_rel_path.to_ascii_lowercase()
    );
    assert_eq!(
        std::fs::read(rootfs_dir.join(&e_upper.host_rel_path)).unwrap(),
        b"UPPERCASE Foo.txt content!"
    );
    assert_eq!(
        std::fs::read(rootfs_dir.join(&e_lower.host_rel_path)).unwrap(),
        b"lowercase foo.txt content!"
    );
    assert_eq!(e_lower.uid, 501);
    assert_eq!(e_lower.gid, 20);
    assert_eq!(e_lower.mode, S_IFREG | 0o600);

    // Verify UF_COMPRESSED decmpfs LZFSE file was transparently decompressed
    let e_comp = loaded
        .lookup("/compressed.bin")
        .expect("/compressed.bin in fsmeta");
    assert_eq!(
        std::fs::read(rootfs_dir.join(&e_comp.host_rel_path)).unwrap(),
        b"Transparently compressed APFS decmpfs LZFSE file content!"
    );

    // Verify symlink preserved losslessly without requiring Windows symlink privileges
    let e_sym = loaded
        .lookup("/link_to_foo")
        .expect("/link_to_foo in fsmeta");
    assert!(e_sym.is_symlink());
    assert_eq!(e_sym.symlink_target, "/Foo.txt");
}
