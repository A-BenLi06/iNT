use std::fs::File;
use std::path::Path;

use wsm_fwprep::aea::{AeaKeySource, AeaRandomReader, parse_fcs_pem_private_key};
use wsm_fwprep::dmg::BlockReader;
use wsm_fwprep::ipsw::IpswArchive;

#[test]
#[ignore]
fn inspect_cryptex_fext() {
    let ipsw_path = Path::new(r"E:\wsm\firmware\UniversalMac_27.3_26C62_Restore.ipsw");
    let pem =
        std::fs::read_to_string(r"E:\wsm\firmware\UniversalMac_27.3_26C62_Restore.ipsw.fcs.pem")
            .unwrap();
    let priv_key = parse_fcs_pem_private_key(&pem).unwrap();

    let mut arch = IpswArchive::open(ipsw_path).unwrap();
    let m = arch.parse_manifest("j313ap").unwrap();
    let cryptex_name = m.cryptex_system_os_path.unwrap();
    let (start, len) = arch.stored_entry_range(&cryptex_name).unwrap().unwrap();
    let f = File::open(ipsw_path).unwrap();
    let mut aea =
        AeaRandomReader::open_range(f, start, len, &AeaKeySource::FcsPrivateKey(priv_key)).unwrap();

    let sb = aea.read_vec(107661 * 4096, 4096).unwrap();
    for off in (960..1120).step_by(8) {
        let v = u64::from_le_bytes(sb[off..off + 8].try_into().unwrap());
        if v != 0 {
            println!("  APSB+{off} (0x{off:x}): u64={v} (0x{v:x})");
        }
    }
    // Check block 107660..107665 or whatever fext_tree_oid is!
    let fext_oid = u64::from_le_bytes(sb[1008..1016].try_into().unwrap());
    let fext_oid2 = u64::from_le_bytes(sb[1032..1040].try_into().unwrap());
    println!("sb[1008]={fext_oid}, sb[1032]={fext_oid2}");

    // Also check if `dyld_shared_cache_arm64e` has xattrs or bsd_flags
    let mut c = wsm_fwprep::apfs::ApfsContainer::open(&mut aea).unwrap();
    c.stream_volume_to_rootfs(0, |meta, _| {
        if meta.path == "/System/Library/dyld/dyld_shared_cache_arm64e"
            || meta.path == "/System/Library/dyld/dyld_shared_cache_arm64e.01"
        {
            let decmp = meta.xattrs.get("com.apple.decmpfs");
            let comp_type = decmp
                .and_then(|d| d.get(4..8))
                .map(|b| u32::from_le_bytes(b.try_into().unwrap()));
            let raw_sz = decmp
                .and_then(|d| d.get(8..16))
                .map(|b| u64::from_le_bytes(b.try_into().unwrap()));
            println!(
                "DSC {} : ino={} bsd_flags=0x{:x} size={} decmpfs_type={:?} raw_sz={:?} decmpfs_len={:?} head={:02x?}",
                meta.path,
                meta.ino,
                meta.bsd_flags,
                meta.size,
                comp_type,
                raw_sz,
                decmp.map(|d| d.len()),
                decmp.map(|d| &d[..d.len().min(32)])
            );
        }
        Ok(())
    })
    .unwrap();
}
