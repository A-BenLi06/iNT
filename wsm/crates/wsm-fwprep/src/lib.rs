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
pub mod trust_cache;

use std::fs::{self, File};
use std::io::{Read, Seek, SeekFrom};
use std::path::{Path, PathBuf};
use std::process::Command;

use crate::aea::{
    AeaKeySource, AeaRandomReader, decrypt_aea_to_writer, parse_aea_prologue_from_reader,
    parse_fcs_pem_private_key,
};
use crate::apfs::{ApfsContainer, ApfsNode};
use crate::cache::dsc::{prepare_shared_cache_with_options, sha256_file};
use crate::data::init_data_volume;
use crate::dmg::{BlockReader, DmgReader, SubBlockReader, find_apfs_partition};
use crate::error::{FwprepError, Result};
use crate::fsmeta::{MaterializeStats, StreamingRootfsMaterializer};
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
    pub fcs_key_pem: Option<PathBuf>,
    pub cryptex_dmg_override: Option<PathBuf>,
    pub rewrite_code: bool,
    pub skip_system_os: bool,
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

fn stream_container_to_rootfs<B: BlockReader>(
    container: &mut ApfsContainer<'_, B>,
    materializer: &mut StreamingRootfsMaterializer,
    is_cryptex: bool,
) -> Result<()> {
    container.stream_volume_to_rootfs(0, |meta, write_cb| {
        let norm = crate::fsmeta::normalize_guest_path(&meta.path);
        if is_cryptex {
            if norm == "/" {
                return Ok(());
            }
            let cryptex_path = format!("/System/Cryptexes/OS{norm}");
            materializer.add_node(&cryptex_path, &meta, write_cb)?;
            if norm.starts_with("/System/") && !materializer.has_guest_path(&norm) {
                materializer.add_alias(&norm, &cryptex_path);
            }
        } else {
            materializer.add_node(&norm, &meta, write_cb)?;
        }
        Ok(())
    })?;
    Ok(())
}

/// Stream all APFS nodes from any `BlockReader` (GPT+APFS or raw APFS) directly into `materializer`.
pub fn stream_block_reader_to_rootfs<B: BlockReader>(
    reader: &mut B,
    materializer: &mut StreamingRootfsMaterializer,
    is_cryptex: bool,
) -> Result<()> {
    if let Some(part) = find_apfs_partition(reader)? {
        let mut sub = SubBlockReader::new(reader, part.byte_offset(), part.byte_length());
        let mut container = ApfsContainer::open(&mut sub)?;
        stream_container_to_rootfs(&mut container, materializer, is_cryptex)
    } else {
        let mut container = ApfsContainer::open(reader)?;
        stream_container_to_rootfs(&mut container, materializer, is_cryptex)
    }
}

/// Resolve the AEA key source for an AEA entry inside an IPSW (checking `--aea-key`, `--fcs-key-pem`,
/// `<ipsw>.fcs.pem` cache, or fetching the public Apple WKMS `com.apple.wkms.fcs-key-url` via `curl.exe`).
fn resolve_aea_key_for_reader<R: Read + Seek>(
    reader: &mut R,
    base_offset: u64,
    opts: &InstallOptions,
) -> Result<AeaKeySource> {
    if let Some(sym) = opts.aea_key {
        return Ok(AeaKeySource::SymmetricKey(sym));
    }
    if let Some(pem_path) = &opts.fcs_key_pem {
        let pem = fs::read_to_string(pem_path)?;
        return Ok(AeaKeySource::FcsPrivateKey(parse_fcs_pem_private_key(
            &pem,
        )?));
    }

    let prologue = parse_aea_prologue_from_reader(reader, base_offset)?;
    let url_bytes = prologue
        .auth_kv
        .get("com.apple.wkms.fcs-key-url")
        .ok_or_else(|| {
            FwprepError::NotFound(
                "AEA image has no com.apple.wkms.fcs-key-url; pass --aea-key or --fcs-key-pem"
                    .into(),
            )
        })?;
    let url = std::str::from_utf8(url_bytes)
        .map_err(|_| FwprepError::invalid("aea", "non-UTF-8 fcs-key-url"))?
        .trim_end_matches('\0')
        .trim();

    let cache_pem_path = PathBuf::from(format!("{}.fcs.pem", opts.ipsw_path.display()));
    if cache_pem_path.exists()
        && let Ok(cached) = fs::read_to_string(&cache_pem_path)
        && let Ok(scalar) = parse_fcs_pem_private_key(&cached)
    {
        return Ok(AeaKeySource::FcsPrivateKey(scalar));
    }

    let curl_bin = if cfg!(windows) { "curl.exe" } else { "curl" };
    let output = Command::new(curl_bin)
        .args(["-fsSL", url])
        .output()
        .map_err(|e| {
            FwprepError::invalid(
                "aea-fcs",
                format!("failed to invoke {curl_bin} for {url}: {e}"),
            )
        })?;
    if !output.status.success() {
        return Err(FwprepError::invalid(
            "aea-fcs",
            format!(
                "{curl_bin} failed fetching FCS key from {url}: {}",
                String::from_utf8_lossy(&output.stderr)
            ),
        ));
    }
    let pem_text = String::from_utf8(output.stdout)
        .map_err(|_| FwprepError::invalid("aea-fcs", "FCS key response is not UTF-8"))?;
    let scalar = parse_fcs_pem_private_key(&pem_text)?;
    let _ = fs::write(&cache_pem_path, &pem_text);
    Ok(AeaKeySource::FcsPrivateKey(scalar))
}

/// A `Read + Seek` view over a `[base, base + len)` range of an underlying `File`.
struct FileRangeReader {
    file: File,
    base: u64,
    len: u64,
    pos: u64,
}

impl FileRangeReader {
    fn open(path: &Path, base: u64, len: u64) -> Result<Self> {
        let mut file = File::open(path)?;
        file.seek(SeekFrom::Start(base))?;
        Ok(Self {
            file,
            base,
            len,
            pos: 0,
        })
    }
}

impl Read for FileRangeReader {
    fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> {
        if self.pos >= self.len || buf.is_empty() {
            return Ok(0);
        }
        let max = (self.len - self.pos).min(buf.len() as u64) as usize;
        let n = self.file.read(&mut buf[..max])?;
        self.pos += n as u64;
        Ok(n)
    }
}

impl Seek for FileRangeReader {
    fn seek(&mut self, pos: SeekFrom) -> std::io::Result<u64> {
        let next = match pos {
            SeekFrom::Start(n) => n as i128,
            SeekFrom::End(d) => self.len as i128 + d as i128,
            SeekFrom::Current(d) => self.pos as i128 + d as i128,
        };
        if next < 0 {
            return Err(std::io::Error::new(
                std::io::ErrorKind::InvalidInput,
                "seek before start of range",
            ));
        }
        let clamped = next as u64;
        self.file.seek(SeekFrom::Start(self.base + clamped))?;
        self.pos = clamped;
        Ok(self.pos)
    }
}

fn stream_ipsw_image_to_rootfs(
    archive: &mut IpswArchive,
    entry_name: &str,
    work_dir: &Path,
    temp_stem: &str,
    opts: &InstallOptions,
    materializer: &mut StreamingRootfsMaterializer,
    is_cryptex: bool,
) -> Result<()> {
    let is_aea = entry_name.to_ascii_lowercase().ends_with(".aea");

    if let Some((start, len)) = archive.stored_entry_range(entry_name)? {
        if is_aea {
            let mut f = File::open(&opts.ipsw_path)?;
            let key_src = resolve_aea_key_for_reader(&mut f, start, opts)?;
            let mut aea_reader = AeaRandomReader::open_range(f, start, len, &key_src)?;
            let mut dmg = DmgReader::open(&mut aea_reader);
            match dmg {
                Ok(ref mut d) => stream_block_reader_to_rootfs(d, materializer, is_cryptex),
                Err(_) => stream_block_reader_to_rootfs(&mut aea_reader, materializer, is_cryptex),
            }
        } else {
            let range = FileRangeReader::open(&opts.ipsw_path, start, len)?;
            let mut dmg = DmgReader::open(range)?;
            stream_block_reader_to_rootfs(&mut dmg, materializer, is_cryptex)
        }
    } else {
        // Deflate-compressed entry (e.g. small synthetic test IPSWs)
        let extracted_path =
            archive.extract_entry_to_file(entry_name, work_dir.join(format!("{temp_stem}.bin")))?;
        if is_aea {
            let mut f = File::open(&extracted_path)?;
            let key_src = resolve_aea_key_for_reader(&mut f, 0, opts)?;
            let file_len = f.metadata()?.len();
            if file_len <= 64 * 1024 * 1024 {
                let aea_bytes = fs::read(&extracted_path)?;
                let dec_dmg_path = work_dir.join(format!("{temp_stem}.dmg"));
                let mut out_f = File::create(&dec_dmg_path)?;
                decrypt_aea_to_writer(&aea_bytes, &key_src, &mut out_f)?;
                let dec_file = File::open(&dec_dmg_path)?;
                let mut dmg = DmgReader::open(dec_file)?;
                stream_block_reader_to_rootfs(&mut dmg, materializer, is_cryptex)
            } else {
                let mut aea_reader = AeaRandomReader::open(f, &key_src)?;
                let mut dmg = DmgReader::open(&mut aea_reader);
                match dmg {
                    Ok(ref mut d) => stream_block_reader_to_rootfs(d, materializer, is_cryptex),
                    Err(_) => {
                        stream_block_reader_to_rootfs(&mut aea_reader, materializer, is_cryptex)
                    }
                }
            }
        } else {
            let f = File::open(&extracted_path)?;
            let mut dmg = DmgReader::open(f)?;
            stream_block_reader_to_rootfs(&mut dmg, materializer, is_cryptex)
        }
    }
}

/// Run the full Phase 1/2 offline preparation pipeline from an Apple Silicon macOS IPSW.
pub fn run_install(opts: &InstallOptions) -> Result<PrepManifest> {
    fs::create_dir_all(&opts.out_dir)?;
    let work_dir = opts.out_dir.join(".work");
    fs::create_dir_all(&work_dir)?;

    let mut archive = IpswArchive::open(&opts.ipsw_path)?;
    let ipsw_manifest = archive.parse_manifest(&opts.board)?;
    if opts.skip_system_os && opts.out_dir.join("manifest.json").exists() {
        let prepared = PrepManifest::read_from_file(opts.out_dir.join("manifest.json"))?;
        trust_cache::check_identity(&prepared, &ipsw_manifest)?;
    }
    let trust_payload = ipsw_manifest
        .static_trust_cache
        .as_ref()
        .map(|asset| trust_cache::extract(&mut archive, asset))
        .transpose()?;
    if trust_payload.is_none() && opts.out_dir.join(trust_cache::FILENAME).exists() {
        return Err(FwprepError::invalid(
            "install",
            "refusing to reuse a stale StaticTrustCache.bin",
        ));
    }

    // 1 & 2 & 3. Stream System OS + Cryptex1,SystemOS directly into rootfs/ + fsmeta.bin
    let rootfs_dir = opts.out_dir.join("rootfs");
    let fsmeta_path = opts.out_dir.join("fsmeta.bin");
    let mut materializer = if opts.skip_system_os && fsmeta_path.exists() {
        let existing = crate::fsmeta::FsMetaIndex::read_from_file(&fsmeta_path)?;
        StreamingRootfsMaterializer::from_existing(&rootfs_dir, existing)?
    } else {
        StreamingRootfsMaterializer::new(&rootfs_dir)?
    };

    if !opts.skip_system_os {
        stream_ipsw_image_to_rootfs(
            &mut archive,
            &ipsw_manifest.system_os_path,
            &work_dir,
            "system_os",
            opts,
            &mut materializer,
            false,
        )?;
    }

    if let Some(override_dmg) = &opts.cryptex_dmg_override {
        let f = File::open(override_dmg)?;
        let mut dmg = DmgReader::open(f)?;
        stream_block_reader_to_rootfs(&mut dmg, &mut materializer, true)?;
    } else if let Some(cryptex_entry) = &ipsw_manifest.cryptex_system_os_path {
        stream_ipsw_image_to_rootfs(
            &mut archive,
            cryptex_entry,
            &work_dir,
            "cryptex_os",
            opts,
            &mut materializer,
            true,
        )?;
    }

    let (fsmeta_idx, fs_stats): (_, MaterializeStats) = materializer.finish();
    fsmeta_idx.write_to_file(&fsmeta_path)?;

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
        let rep = prepare_shared_cache_with_options(&main_dsc, &cache_out, opts.rewrite_code)?;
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
        static_trust_cache_sha256: trust_payload
            .as_deref()
            .map(|payload| trust_cache::install(&opts.out_dir, payload))
            .transpose()?,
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
