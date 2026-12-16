pub mod aea;
pub mod apfs;
pub mod cache;
pub mod codec;
pub mod data;
pub mod dmg;
pub mod error;
pub mod fsmeta;
pub mod ipsw;
pub mod manifest;
pub mod registry;

use std::fs::{self, File};
use std::path::{Path, PathBuf};

use crate::aea::{AeaKeySource, decrypt_aea_to_writer};
use crate::apfs::{ApfsContainer, ApfsNode};
use crate::cache::arm64e_rewrite::rewrite_standalone_macho_file;
use crate::cache::dsc::{prepare_shared_cache, sha256_file};
use crate::data::init_data_volume;
use crate::dmg::{BlockReader, DmgReader, SubBlockReader, find_apfs_partition};
use crate::error::{FwprepError, Result};
use crate::fsmeta::{MaterializeStats, materialize_rootfs};
use crate::ipsw::IpswArchive;
use crate::manifest::{
    ManifestCacheSummary, ManifestFsSummary, ManifestRegistrySummary, ManifestSubcache,
    PrepManifest,
};
use crate::registry::build_registry_from_im4p;

/// Configuration for the end-to-end `wsm-fwprep install` pipeline.
#[derive(Debug, Clone)]
pub struct InstallOptions {
    pub ipsw_path: PathBuf,
    pub out_dir: PathBuf,
    pub board: String,
    pub aea_key: Option<[u8; 32]>,
    pub cryptex_dmg_override: Option<PathBuf>,
}

/// Extract all APFS nodes from a UDIF DMG (auto-detecting GPT APFS partition or raw APFS).
pub fn extract_nodes_from_dmg(dmg_path: impl AsRef<Path>) -> Result<Vec<ApfsNode>> {
    let file = File::open(dmg_path.as_ref())?;
    let mut dmg = DmgReader::open(file)?;
    extract_nodes_from_block_reader(&mut dmg)
}

/// Extract all APFS nodes from any `BlockReader` (GPT+APFS or raw APFS).
pub fn extract_nodes_from_block_reader<B: BlockReader>(reader: &mut B) -> Result<Vec<ApfsNode>> {
    if let Some(part) = find_apfs_partition(reader)? {
        let mut sub = SubBlockReader::new(reader, part.byte_offset(), part.byte_length());
        let mut container = ApfsContainer::open(&mut sub)?;
        let dump = container.extract_volume(0)?;
        Ok(dump.nodes)
    } else {
        let mut container = ApfsContainer::open(reader)?;
        let dump = container.extract_volume(0)?;
        Ok(dump.nodes)
    }
}

/// Run the full Phase 1 offline preparation pipeline from an Apple Silicon macOS IPSW.
pub fn run_install(opts: &InstallOptions) -> Result<PrepManifest> {
    fs::create_dir_all(&opts.out_dir)?;
    let work_dir = opts.out_dir.join(".work");
    fs::create_dir_all(&work_dir)?;

    let mut archive = IpswArchive::open(&opts.ipsw_path)?;
    let ipsw_manifest = archive.parse_manifest(&opts.board)?;

    // 1. Extract System OS DMG and parse APFS
    let sys_dmg_path = archive.extract_entry_to_file(
        &ipsw_manifest.system_os_path,
        work_dir.join("system_os.dmg"),
    )?;
    let system_nodes = extract_nodes_from_dmg(&sys_dmg_path)?;

    // 2. Extract Cryptex1,SystemOS (either via --cryptex-dmg override or AEA decrypt)
    let cryptex_nodes = if let Some(override_dmg) = &opts.cryptex_dmg_override {
        extract_nodes_from_dmg(override_dmg)?
    } else if let Some(cryptex_entry) = &ipsw_manifest.cryptex_system_os_path {
        let extracted_path = archive.extract_entry_to_file(
            cryptex_entry,
            work_dir.join("cryptex_os.bin"),
        )?;
        if cryptex_entry.to_ascii_lowercase().ends_with(".aea") {
            let key = opts.aea_key.ok_or_else(|| {
                FwprepError::NotFound(
                    "Cryptex1,SystemOS is AEA-encrypted; pass --aea-key <hex/base64> or --cryptex-dmg <path>"
                        .into(),
                )
            })?;
            let aea_bytes = fs::read(&extracted_path)?;
            let dec_dmg_path = work_dir.join("cryptex_os.dmg");
            let mut out_f = File::create(&dec_dmg_path)?;
            decrypt_aea_to_writer(&aea_bytes, &AeaKeySource::SymmetricKey(key), &mut out_f)?;
            extract_nodes_from_dmg(&dec_dmg_path)?
        } else {
            extract_nodes_from_dmg(&extracted_path)?
        }
    } else {
        Vec::new()
    };

    // 3. Materialize rootfs/ + fsmeta.bin
    let rootfs_dir = opts.out_dir.join("rootfs");
    let (fsmeta_idx, fs_stats): (_, MaterializeStats) =
        materialize_rootfs(&system_nodes, &cryptex_nodes, &rootfs_dir)?;
    let fsmeta_path = opts.out_dir.join("fsmeta.bin");
    fsmeta_idx.write_to_file(&fsmeta_path)?;

    // Rewrite standalone arm64e critical binaries if present (dyld, launchd)
    for critical_guest_path in ["/usr/lib/dyld", "/sbin/launchd"] {
        if let Some(entry) = fsmeta_idx.lookup(critical_guest_path)
            && !entry.host_rel_path.is_empty()
        {
            let host_file = rootfs_dir.join(&entry.host_rel_path);
            if host_file.exists() {
                let _ = rewrite_standalone_macho_file(&host_file);
            }
        }
    }

    let fs_summary = ManifestFsSummary {
        fsmeta_sha256: sha256_file(&fsmeta_path)?,
        total_entries: fs_stats.total_entries,
        files: fs_stats.files,
        dirs: fs_stats.dirs,
        symlinks: fs_stats.symlinks,
        remapped_host_names: fs_stats.remapped_host_names,
    };

    // 4. Prepare dyld_shared_cache_arm64e if present in rootfs
    let cache_summary = if let Some(main_dsc) = find_shared_cache_in_rootfs(&rootfs_dir) {
        let cache_out = opts.out_dir.join("cache");
        let rep = prepare_shared_cache(&main_dsc, &cache_out)?;
        let patches_sha = sha256_file(cache_out.join("cache_patches.bin"))?;
        Some(ManifestCacheSummary {
            main_cache: rep.main_cache_name,
            main_uuid: rep.main_uuid,
            shared_region_start: rep.shared_region_start,
            total_rebased_pointers: rep.total_rebased_pointers,
            instructions_scanned: rep.rewrite_stats.instructions_scanned,
            pac_rewritten: rep.rewrite_stats.pac_rewritten,
            tls_rewritten: rep.rewrite_stats.tls_rewritten,
            ldraa_fallback_svcs: rep.rewrite_stats.ldraa_fallback_svcs,
            total_patches: rep.total_patches,
            patches_sha256: patches_sha,
            subcaches: rep
                .subcaches
                .into_iter()
                .map(|s| ManifestSubcache {
                    filename: s.filename,
                    uuid: s.uuid,
                    sha256: s.sha256,
                    size_bytes: s.size_bytes,
                    rebased_pointers: s.rebased_pointers,
                })
                .collect(),
        })
    } else {
        None
    };

    // 5. Build IOKit registry.bin from DeviceTree IM4P
    let registry_summary = if let Some(dt_entry) = &ipsw_manifest.device_tree_path {
        let im4p_bytes = archive.read_entry_bytes(dt_entry)?;
        let reg_path = opts.out_dir.join("registry.bin");
        let tree = build_registry_from_im4p(&im4p_bytes, &reg_path, None)?;
        Some(ManifestRegistrySummary {
            registry_sha256: sha256_file(&reg_path)?,
            node_count: tree.node_count(),
        })
    } else {
        None
    };

    // 6. Initialize writable Data/ directory
    let _data_rep = init_data_volume(opts.out_dir.join("Data"), &ipsw_manifest.device_class)?;

    // Clean up temporary .work directory
    let _ = fs::remove_dir_all(&work_dir);

    // 7. Write manifest.json
    let manifest = PrepManifest {
        schema_version: 1,
        product_version: ipsw_manifest.product_version,
        product_build_version: ipsw_manifest.product_build_version,
        device_class: ipsw_manifest.device_class,
        fs: Some(fs_summary),
        cache: cache_summary,
        registry: registry_summary,
        data_initialized: true,
    };
    manifest.write_to_file(opts.out_dir.join("manifest.json"))?;
    Ok(manifest)
}

fn find_shared_cache_in_rootfs(rootfs_dir: &Path) -> Option<PathBuf> {
    let candidates = [
        "System/Cryptexes/OS/System/Library/dyld/dyld_shared_cache_arm64e",
        "System/Library/dyld/dyld_shared_cache_arm64e",
        "System/Volumes/Preboot/Cryptexes/OS/System/Library/dyld/dyld_shared_cache_arm64e",
    ];
    for rel in candidates {
        let p = rootfs_dir.join(rel);
        if p.exists() {
            return Some(p);
        }
    }
    None
}
