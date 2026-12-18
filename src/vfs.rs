//! Guest Virtual File System (`GuestVfs`) backed by `runtime-out/fsmeta.bin`, `rootfs/`,
//! and writable `Data/` overlay.

use std::collections::{BTreeMap, HashMap};
use std::fs;
use std::path::{Path, PathBuf};

use wsm_fwprep::fsmeta::{FsMetaEntry, FsMetaIndex, normalize_guest_path};

// Firmware links are resolved in guest space. Never follow host links or
// junctions when translating the resulting name into a Windows path.
fn checked_child(root: &Path, rel: &str) -> Result<PathBuf, i32> {
    let mut path = root.to_path_buf();
    for seg in std::iter::once("").chain(rel.split('/').filter(|s| !s.is_empty())) {
        if !seg.is_empty() {
            // Reject Win32 drive names, alternate data streams, path aliases
            // and reserved devices before calling any host filesystem API.
            let stem = seg
                .split('.')
                .next()
                .unwrap()
                .trim_end()
                .to_ascii_uppercase();
            if seg.ends_with(['.', ' '])
                || seg.contains(['\\', ':', '\0', '<', '>', '"', '|', '?', '*'])
                || matches!(
                    stem.as_str(),
                    "CON" | "AUX" | "PRN" | "NUL" | "CONIN$" | "CONOUT$"
                )
                || stem
                    .strip_prefix("COM")
                    .or_else(|| stem.strip_prefix("LPT"))
                    .is_some_and(|s| {
                        matches!(
                            s,
                            "0" | "1"
                                | "2"
                                | "3"
                                | "4"
                                | "5"
                                | "6"
                                | "7"
                                | "8"
                                | "9"
                                | "¹"
                                | "²"
                                | "³"
                        )
                    })
            {
                return Err(13); // EACCES
            }
            path.push(seg);
        }
        match fs::symlink_metadata(&path) {
            Ok(meta) => {
                #[cfg(windows)]
                let link = std::os::windows::fs::MetadataExt::file_attributes(&meta) & 0x400 != 0;
                #[cfg(not(windows))]
                let link = meta.is_symlink();
                if link {
                    return Err(13);
                }
            }
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => {}
            Err(e) if e.kind() == std::io::ErrorKind::NotADirectory => return Err(20),
            Err(_) => return Err(13),
        }
    }
    Ok(path)
}

pub const GUEST_DEV_ROOTFS: u32 = 0x0100_0001;
pub const GUEST_DEV_DATA: u32 = 0x0100_0002;
pub const GUEST_DEV_DEVFS: u32 = 0x0100_0003;

pub const S_IFMT: u16 = 0o170000;
pub const S_IFCHR: u16 = 0o020000;
pub const S_IFDIR: u16 = 0o040000;
pub const S_IFREG: u16 = 0o100000;
pub const S_IFLNK: u16 = 0o120000;

pub const DT_UNKNOWN: u8 = 0;
pub const DT_CHR: u8 = 2;
pub const DT_DIR: u8 = 4;
pub const DT_REG: u8 = 8;
pub const DT_LNK: u8 = 10;

/// Resolved guest filesystem node metadata.
#[derive(Debug, Clone)]
pub struct GuestStat {
    pub canonical_path: String,
    pub host_path: Option<PathBuf>,
    pub dev: u32,
    pub ino: u64,
    pub mode: u16,
    pub uid: u32,
    pub gid: u32,
    pub size: u64,
    pub bsd_flags: u32,
    pub symlink_target: Option<String>,
}

#[derive(Debug, Clone)]
pub struct GuestDirEntry {
    pub name: String,
    pub ino: u64,
    pub d_type: u8,
}

/// Read-only `rootfs/` + `fsmeta.bin` + writable `Data/` overlay VFS.
pub struct GuestVfs {
    pub runtime_dir: PathBuf,
    pub rootfs_dir: PathBuf,
    pub data_dir: PathBuf,
    pub cache_dir: PathBuf,
    index: FsMetaIndex,
    /// Only dynamic nodes need tables. Firmware inode N corresponds to
    /// record N - 2 in the immutable, sorted fsmeta index.
    ino_to_path: HashMap<(u32, u64), String>,
    path_to_ino: HashMap<String, (u32, u64)>,
    next_dynamic_ino: u64,
}

impl GuestVfs {
    pub fn open(runtime_dir: impl AsRef<Path>) -> Result<Self, String> {
        let runtime_dir = runtime_dir.as_ref().to_path_buf();
        let rootfs_dir = runtime_dir.join("rootfs");
        let data_dir = runtime_dir.join("Data");
        let cache_dir = runtime_dir.join("cache");
        let fsmeta_path = runtime_dir.join("fsmeta.bin");

        let index = if fsmeta_path.exists() {
            // Let concurrent workers share the file cache while decoding.
            // A private read buffer can otherwise cost hundreds of MB per spawn.
            #[cfg(windows)]
            let result = FsMetaIndex::from_bytes(
                crate::vm::MappedFile::open_readonly(&fsmeta_path)?.as_slice(),
            );
            #[cfg(not(windows))]
            let result = FsMetaIndex::read_from_file(&fsmeta_path);
            result.map_err(|e| format!("read fsmeta.bin: {e}"))?
        } else {
            FsMetaIndex {
                entries: Vec::new(),
            }
        };

        let next_dynamic_ino = (index.entries.len() as u64) + 1_000_000;
        let mut vfs = Self {
            runtime_dir,
            rootfs_dir,
            data_dir,
            cache_dir,
            index,
            ino_to_path: HashMap::new(),
            path_to_ino: HashMap::new(),
            next_dynamic_ino,
        };
        // Register synthetic `/dev/null`, `/dev/zero`, `/dev/urandom`, `/dev/random`.
        for dev_path in [
            "/dev",
            "/dev/null",
            "/dev/zero",
            "/dev/urandom",
            "/dev/random",
        ] {
            vfs.intern_ino(GUEST_DEV_DEVFS, dev_path);
        }
        Ok(vfs)
    }

    /// Create an empty/synthetic VFS for unit tests (without needing a full IPSW `runtime-out`).
    pub fn empty_at(runtime_dir: impl AsRef<Path>) -> Self {
        let runtime_dir = runtime_dir.as_ref().to_path_buf();
        let mut vfs = Self {
            rootfs_dir: runtime_dir.join("rootfs"),
            data_dir: runtime_dir.join("Data"),
            cache_dir: runtime_dir.join("cache"),
            runtime_dir,
            index: FsMetaIndex {
                entries: Vec::new(),
            },
            ino_to_path: HashMap::new(),
            path_to_ino: HashMap::new(),
            next_dynamic_ino: 1_000_000,
        };
        for dev_path in [
            "/",
            "/dev",
            "/dev/null",
            "/dev/zero",
            "/dev/urandom",
            "/dev/random",
        ] {
            vfs.intern_ino(GUEST_DEV_DEVFS, dev_path);
        }
        vfs
    }

    fn root_index(&self, canonical_path: &str) -> Option<usize> {
        self.index
            .entries
            .binary_search_by(|e| e.guest_path.as_str().cmp(canonical_path))
            .ok()
    }

    pub fn intern_ino(&mut self, dev: u32, canonical_path: &str) -> (u32, u64) {
        if dev == GUEST_DEV_ROOTFS
            && let Some(i) = self.root_index(canonical_path)
        {
            return (dev, i as u64 + 2);
        }
        if let Some(&pair) = self.path_to_ino.get(canonical_path) {
            if pair.0 == dev {
                return pair;
            }
            self.ino_to_path.remove(&pair);
        }
        let ino = self.next_dynamic_ino;
        self.next_dynamic_ino += 1;
        self.path_to_ino
            .insert(canonical_path.to_string(), (dev, ino));
        self.ino_to_path
            .insert((dev, ino), canonical_path.to_string());
        (dev, ino)
    }

    pub fn path_for_dev_ino(&self, dev: u32, ino: u64) -> Option<&str> {
        if dev == GUEST_DEV_ROOTFS
            && let Some(i) = ino.checked_sub(2).and_then(|n| usize::try_from(n).ok())
            && let Some(entry) = self.index.entries.get(i)
        {
            let path = entry.guest_path.as_str();
            return (!self.path_to_ino.contains_key(path)).then_some(path);
        }
        self.ino_to_path.get(&(dev, ino)).map(String::as_str)
    }

    /// Update cached Data object identities only after a successful host
    /// rename or unlink, including any previously resolved descendants.
    pub(crate) fn move_data_node(&mut self, from: &str, to: Option<&str>) {
        if let Some(to) = to
            && let Some(replaced) = self.path_to_ino.remove(to)
        {
            self.ino_to_path.remove(&replaced);
        }
        let prefix = format!("{from}/");
        let paths: Vec<_> = self
            .path_to_ino
            .iter()
            .filter(|(p, id)| {
                id.0 == GUEST_DEV_DATA && (p.as_str() == from || p.starts_with(&prefix))
            })
            .map(|(p, id)| (p.clone(), *id))
            .collect();
        for (old, id) in paths {
            self.path_to_ino.remove(&old);
            self.ino_to_path.remove(&id);
            if let Some(to) = to {
                let new = format!("{to}{}", &old[from.len()..]);
                self.path_to_ino.insert(new.clone(), id);
                self.ino_to_path.insert(id, new);
            }
        }
    }

    /// Resolve a guest path relative to `cwd`, normalizing `.` / `..` and following up to 32
    /// symlinks (unless `follow_final_symlink == false`, as in `lstat`).
    pub fn resolve_path(
        &self,
        cwd: &str,
        raw_path: &str,
        follow_final_symlink: bool,
    ) -> Result<String, i32> {
        if raw_path.is_empty() {
            return Err(2); // ENOENT
        }
        let mut current = if raw_path.starts_with('/') {
            raw_path.to_string()
        } else if cwd == "/" {
            format!("/{raw_path}")
        } else {
            format!("{cwd}/{raw_path}")
        };

        let mut hops = 0usize;
        loop {
            let mut parts: Vec<String> = Vec::new();
            let raw_segs: Vec<&str> = current.split('/').filter(|s| !s.is_empty()).collect();
            let mut restarted = false;

            for (idx, seg) in raw_segs.iter().enumerate() {
                if *seg == "." {
                    continue;
                }
                if *seg == ".." {
                    parts.pop();
                    continue;
                }
                parts.push((*seg).to_string());
                let is_last = idx + 1 == raw_segs.len();
                if is_last && !follow_final_symlink {
                    continue;
                }
                let probe = format!("/{}", parts.join("/"));
                if let Some(target) = self.read_symlink_direct(&probe) {
                    hops += 1;
                    if hops > 32 {
                        return Err(62); // ELOOP
                    }
                    let rest = if is_last {
                        String::new()
                    } else {
                        format!("/{}", raw_segs[idx + 1..].join("/"))
                    };
                    if target.starts_with('/') {
                        current = format!("{target}{rest}");
                    } else {
                        parts.pop();
                        let base = if parts.is_empty() {
                            String::new()
                        } else {
                            format!("/{}", parts.join("/"))
                        };
                        current = format!("{base}/{target}{rest}");
                    }
                    restarted = true;
                    break;
                }
            }

            if !restarted {
                return Ok(if parts.is_empty() {
                    "/".to_string()
                } else {
                    format!("/{}", parts.join("/"))
                });
            }
        }
    }

    // Store a guest link as an empty file plus a named NTFS data stream.
    // Its target is interpreted only by resolve_path, never by Windows.
    pub(crate) fn link_stream(path: &Path) -> PathBuf {
        let mut name = path.as_os_str().to_owned();
        name.push(":wsm.symlink");
        PathBuf::from(name)
    }

    fn data_link(&self, canonical: &str) -> Option<String> {
        let path = self.data_overlay_host_path(canonical)?;
        let md = fs::metadata(&path).ok()?;
        if !md.is_file() || md.len() != 0 {
            return None;
        }
        let stream = Self::link_stream(&path);
        if fs::metadata(&stream).ok()?.len() > 1024 {
            return None;
        }
        fs::read_to_string(stream).ok().filter(|s| !s.is_empty())
    }

    fn read_symlink_direct(&self, canonical_path: &str) -> Option<String> {
        if let Some(target) = self.data_link(canonical_path) {
            return Some(target);
        }
        // Built-in macOS firmlink/symlink aliases when fsmeta doesn't list them
        match canonical_path {
            "/var" => {
                if let Some(e) = self.index.lookup("/var")
                    && e.is_symlink()
                {
                    return Some(e.symlink_target.clone());
                }
                return Some("private/var".to_string());
            }
            "/tmp" => {
                if let Some(e) = self.index.lookup("/tmp")
                    && e.is_symlink()
                {
                    return Some(e.symlink_target.clone());
                }
                return Some("private/tmp".to_string());
            }
            "/etc" => {
                if let Some(e) = self.index.lookup("/etc")
                    && e.is_symlink()
                {
                    return Some(e.symlink_target.clone());
                }
                return Some("private/etc".to_string());
            }
            _ => {}
        }
        let e = self.index.lookup(canonical_path)?;
        if e.is_symlink() && !e.symlink_target.is_empty() {
            Some(e.symlink_target.clone())
        } else {
            None
        }
    }

    /// Map writable guest paths (`/private/var/...`, `/private/tmp/...`, `/Users/...`, `/Library/Preferences/...`) to `Data/...`.
    pub fn data_overlay_host_path(&self, canonical_path: &str) -> Option<PathBuf> {
        let stripped = canonical_path.strip_prefix('/')?;
        if canonical_path == "/private/var"
            || canonical_path.starts_with("/private/var/")
            || canonical_path == "/private/tmp"
            || canonical_path.starts_with("/private/tmp/")
            || canonical_path == "/Library/Preferences"
            || canonical_path.starts_with("/Library/Preferences/")
            || canonical_path == "/Users"
            || canonical_path.starts_with("/Users/")
        {
            checked_child(&self.data_dir, stripped).ok()
        } else {
            None
        }
    }

    pub fn stat(
        &mut self,
        cwd: &str,
        raw_path: &str,
        follow_symlink: bool,
    ) -> Result<GuestStat, i32> {
        let canonical = self.resolve_path(cwd, raw_path, follow_symlink)?;
        self.stat_canonical(&canonical)
    }

    pub fn stat_canonical(&mut self, canonical: &str) -> Result<GuestStat, i32> {
        let canonical = normalize_guest_path(canonical);

        // 1. Virtual `/dev/*` nodes
        if canonical == "/dev" {
            let (dev, ino) = self.intern_ino(GUEST_DEV_DEVFS, "/dev");
            return Ok(GuestStat {
                canonical_path: canonical,
                host_path: None,
                dev,
                ino,
                mode: S_IFDIR | 0o555,
                uid: 0,
                gid: 0,
                size: 0,
                bsd_flags: 0,
                symlink_target: None,
            });
        }
        if matches!(
            canonical.as_str(),
            "/dev/null"
                | "/dev/zero"
                | "/dev/urandom"
                | "/dev/random"
                | "/dev/tty"
                | "/dev/console"
        ) {
            let (dev, ino) = self.intern_ino(GUEST_DEV_DEVFS, &canonical);
            return Ok(GuestStat {
                canonical_path: canonical,
                host_path: None,
                dev,
                ino,
                mode: S_IFCHR | 0o666,
                uid: 0,
                gid: 0,
                size: 0,
                bsd_flags: 0,
                symlink_target: None,
            });
        }

        // 2. Check writable Data/ overlay first
        if let Some(host_p) = self.data_overlay_host_path(&canonical)
            && let Ok(md) = fs::metadata(&host_p)
        {
            let (dev, ino) = self.intern_ino(GUEST_DEV_DATA, &canonical);
            let target = self.data_link(&canonical);
            let mode = if target.is_some() {
                S_IFLNK | 0o777
            } else if md.is_dir() {
                S_IFDIR | 0o755
            } else {
                S_IFREG | 0o644
            };
            return Ok(GuestStat {
                canonical_path: canonical,
                host_path: Some(host_p),
                dev,
                ino,
                mode,
                uid: 0,
                gid: 0,
                size: target.as_ref().map_or(md.len(), |s| s.len() as u64),
                bsd_flags: 0,
                symlink_target: target,
            });
        }

        // 3. Check `fsmeta.bin` index
        if let Some(i) = self.root_index(&canonical) {
            let entry = &self.index.entries[i];
            let host_path = if entry.host_rel_path.is_empty() {
                if canonical == "/" {
                    Some(self.rootfs_dir.clone())
                } else {
                    None
                }
            } else {
                Some(checked_child(&self.rootfs_dir, &entry.host_rel_path)?)
            };
            return Ok(GuestStat {
                canonical_path: canonical,
                host_path,
                dev: GUEST_DEV_ROOTFS,
                ino: i as u64 + 2,
                mode: entry.mode,
                uid: entry.uid,
                gid: entry.gid,
                size: entry.size,
                bsd_flags: entry.bsd_flags as u32,
                symlink_target: if entry.is_symlink() {
                    Some(entry.symlink_target.clone())
                } else {
                    None
                },
            });
        }

        // 4. Direct host fallback inside `rootfs/` (for files present on disk without fsmeta entry)
        let rel = canonical.trim_start_matches('/');
        let direct = checked_child(&self.rootfs_dir, rel)?;
        if let Ok(md) = fs::metadata(&direct) {
            let (dev, ino) = self.intern_ino(GUEST_DEV_ROOTFS, &canonical);
            let mode = if md.is_dir() {
                S_IFDIR | 0o755
            } else {
                S_IFREG | 0o755
            };
            return Ok(GuestStat {
                canonical_path: canonical,
                host_path: Some(direct),
                dev,
                ino,
                mode,
                uid: 0,
                gid: 0,
                size: md.len(),
                bsd_flags: 0,
                symlink_target: None,
            });
        }

        Err(2) // ENOENT
    }

    pub fn lookup_fsmeta(&self, canonical_path: &str) -> Option<&FsMetaEntry> {
        self.index.lookup(canonical_path)
    }

    pub fn read_dir(&mut self, canonical_dir: &str) -> Result<Vec<GuestDirEntry>, i32> {
        let dir = normalize_guest_path(canonical_dir);
        let st = self.stat_canonical(&dir)?;
        if (st.mode & S_IFMT) != S_IFDIR {
            return Err(20); // ENOTDIR
        }

        let mut entries: BTreeMap<String, GuestDirEntry> = BTreeMap::new();
        entries.insert(
            ".".to_string(),
            GuestDirEntry {
                name: ".".to_string(),
                ino: st.ino,
                d_type: DT_DIR,
            },
        );
        let parent = parent_of(&dir).to_string();
        let parent_ino = self
            .stat_canonical(&parent)
            .map(|p| p.ino)
            .unwrap_or(st.ino);
        entries.insert(
            "..".to_string(),
            GuestDirEntry {
                name: "..".to_string(),
                ino: parent_ino,
                d_type: DT_DIR,
            },
        );

        // 1. Enumerate the sorted prefix range. Skip nested subtrees as
        // contiguous runs, so listing / doesn't visit every firmware file.
        let prefix = format!("{}/", dir.trim_end_matches('/'));
        let items = &self.index.entries;
        let mut idx = items.partition_point(|e| e.guest_path <= prefix);
        while let Some(e) = items.get(idx) {
            let Some(name) = e.guest_path.strip_prefix(&prefix) else {
                break;
            };
            if let Some(slash) = name.find('/') {
                let subtree = &e.guest_path[..prefix.len() + slash + 1];
                idx += items[idx..].partition_point(|child| child.guest_path.starts_with(subtree));
                continue;
            }
            let name = name.to_string();
            let (_, ino) = self
                .path_to_ino
                .get(&e.guest_path)
                .copied()
                .unwrap_or((GUEST_DEV_ROOTFS, idx as u64 + 2));
            let d_type = mode_to_dtype(e.mode);
            entries.insert(name.clone(), GuestDirEntry { name, ino, d_type });
            idx += 1;
        }

        // 2. Fallback / overlay entries from host Data/ or rootfs/ directory
        let mut scan_dirs = Vec::new();
        if let Some(overlay_dir) = self.data_overlay_host_path(&dir)
            && overlay_dir.is_dir()
        {
            scan_dirs.push((GUEST_DEV_DATA, overlay_dir));
        }
        if entries.len() <= 2
            && st.dev == GUEST_DEV_ROOTFS
            && let Some(host_dir) = st.host_path
            && host_dir.is_dir()
        {
            scan_dirs.push((GUEST_DEV_ROOTFS, host_dir));
        }

        for (dev, host_dir) in scan_dirs {
            if let Ok(rd) = fs::read_dir(host_dir) {
                for item in rd.flatten() {
                    let name = item.file_name().to_string_lossy().into_owned();
                    if dev != GUEST_DEV_DATA && entries.contains_key(&name) {
                        continue;
                    }
                    let child_guest = if dir == "/" {
                        format!("/{name}")
                    } else {
                        format!("{dir}/{name}")
                    };
                    let (_, ino) = self.intern_ino(dev, &child_guest);
                    let d_type = item
                        .file_type()
                        .ok()
                        .map(|ft| {
                            if ft.is_dir() {
                                DT_DIR
                            } else if ft.is_symlink() || self.data_link(&child_guest).is_some() {
                                DT_LNK
                            } else {
                                DT_REG
                            }
                        })
                        .unwrap_or(DT_UNKNOWN);
                    entries.insert(name.clone(), GuestDirEntry { name, ino, d_type });
                }
            }
        }

        Ok(entries.into_values().collect())
    }
}

fn parent_of(path: &str) -> &str {
    match path.rfind('/') {
        Some(0) | None => "/",
        Some(idx) => &path[..idx],
    }
}

fn mode_to_dtype(mode: u16) -> u8 {
    match mode & S_IFMT {
        S_IFDIR => DT_DIR,
        S_IFREG => DT_REG,
        S_IFLNK => DT_LNK,
        S_IFCHR => DT_CHR,
        _ => DT_UNKNOWN,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn firmware_directory_and_inode_lookups_share_one_sorted_index() {
        let entries = [
            "/",
            "/a",
            "/a-b",
            "/a/b",
            "/a/b/深",
            "/a/b/深/child",
            "/a/c",
            "/a0",
            "/z",
        ]
        .map(|path| FsMetaEntry {
            guest_path: path.to_string(),
            host_rel_path: String::new(),
            symlink_target: String::new(),
            mode: S_IFDIR | 0o755,
            uid: 0,
            gid: 0,
            bsd_flags: 0,
            size: 0,
            xattrs: BTreeMap::new(),
        })
        .into();
        let root = std::env::temp_dir().join(format!("wsm-fsmeta-{}", std::process::id()));
        fs::create_dir(&root).unwrap();
        FsMetaIndex { entries }
            .write_to_file(root.join("fsmeta.bin"))
            .unwrap();
        let mut vfs = GuestVfs::open(&root).unwrap();
        let dynamic_nodes = vfs.path_to_ino.len();
        for (path, expected) in [
            ("/", &[".", "..", "a", "a-b", "a0", "z"][..]),
            ("/a", &[".", "..", "b", "c"]),
            ("/a/b", &[".", "..", "深"]),
        ] {
            let entries = vfs.read_dir(path).unwrap();
            assert_eq!(
                entries.iter().map(|e| e.name.as_str()).collect::<Vec<_>>(),
                expected
            );
            for entry in entries {
                let stat = vfs.stat(path, &entry.name, true).unwrap();
                assert_eq!(stat.ino, entry.ino);
                assert_eq!(
                    vfs.path_for_dev_ino(stat.dev, stat.ino),
                    Some(stat.canonical_path.as_str())
                );
            }
        }
        assert_eq!(vfs.path_to_ino.len(), dynamic_nodes);
        assert_eq!(vfs.ino_to_path.len(), dynamic_nodes);
        assert_eq!(vfs.path_for_dev_ino(GUEST_DEV_ROOTFS, 1), None);
        assert_eq!(vfs.path_for_dev_ino(GUEST_DEV_ROOTFS, u64::MAX), None);
        let original = vfs.intern_ino(GUEST_DEV_ROOTFS, "/a");
        let overlay = vfs.intern_ino(GUEST_DEV_DATA, "/a");
        assert_eq!(vfs.path_for_dev_ino(original.0, original.1), None);
        assert_eq!(vfs.path_for_dev_ino(overlay.0, overlay.1), Some("/a"));
        vfs.move_data_node("/a", None);
        assert_eq!(vfs.path_for_dev_ino(original.0, original.1), Some("/a"));
        drop(vfs);
        fs::remove_file(root.join("fsmeta.bin")).unwrap();
        fs::remove_dir(root).unwrap();
    }
}
