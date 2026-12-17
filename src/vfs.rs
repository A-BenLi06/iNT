//! Guest Virtual File System (`GuestVfs`) backed by `runtime-out/fsmeta.bin`, `rootfs/`,
//! and writable `Data/` overlay.

use std::collections::{BTreeMap, HashMap};
use std::fs;
use std::path::{Path, PathBuf};

use wsm_fwprep::fsmeta::{FsMetaEntry, FsMetaIndex, normalize_guest_path};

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
    /// Map parent canonical guest dir -> child entry indices in `index.entries`.
    children: HashMap<String, Vec<usize>>,
    /// Bidirectional `(dev, ino) <-> canonical_guest_path` table.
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
            FsMetaIndex::read_from_file(&fsmeta_path)
                .map_err(|e| format!("read fsmeta.bin: {e}"))?
        } else {
            FsMetaIndex {
                entries: Vec::new(),
            }
        };

        let mut children: HashMap<String, Vec<usize>> = HashMap::new();
        let mut ino_to_path = HashMap::new();
        let mut path_to_ino = HashMap::new();

        for (i, e) in index.entries.iter().enumerate() {
            let ino = (i as u64) + 2;
            ino_to_path.insert((GUEST_DEV_ROOTFS, ino), e.guest_path.clone());
            path_to_ino.insert(e.guest_path.clone(), (GUEST_DEV_ROOTFS, ino));

            if e.guest_path != "/" {
                let parent = parent_of(&e.guest_path);
                children.entry(parent.to_string()).or_default().push(i);
            }
        }

        let next_dynamic_ino = (index.entries.len() as u64) + 1_000_000;
        let mut vfs = Self {
            runtime_dir,
            rootfs_dir,
            data_dir,
            cache_dir,
            index,
            children,
            ino_to_path,
            path_to_ino,
            next_dynamic_ino,
        };
        // Register synthetic `/dev/null`, `/dev/zero`, `/dev/urandom`, `/dev/random`.
        for dev_path in ["/dev", "/dev/null", "/dev/zero", "/dev/urandom", "/dev/random"] {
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
            children: HashMap::new(),
            ino_to_path: HashMap::new(),
            path_to_ino: HashMap::new(),
            next_dynamic_ino: 1_000_000,
        };
        for dev_path in ["/", "/dev", "/dev/null", "/dev/zero", "/dev/urandom", "/dev/random"] {
            vfs.intern_ino(GUEST_DEV_DEVFS, dev_path);
        }
        vfs
    }

    pub fn intern_ino(&mut self, dev: u32, canonical_path: &str) -> (u32, u64) {
        if let Some(&pair) = self.path_to_ino.get(canonical_path) {
            return pair;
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
        self.ino_to_path.get(&(dev, ino)).map(String::as_str)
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

    fn read_symlink_direct(&self, canonical_path: &str) -> Option<String> {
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

    /// Map writable guest paths (`/private/var/...`, `/private/tmp/...`, `/Users/...`) to `Data/...`.
    pub fn data_overlay_host_path(&self, canonical_path: &str) -> Option<PathBuf> {
        let stripped = canonical_path.strip_prefix('/')?;
        if canonical_path == "/private/var"
            || canonical_path.starts_with("/private/var/")
            || canonical_path == "/private/tmp"
            || canonical_path.starts_with("/private/tmp/")
            || canonical_path == "/Users"
            || canonical_path.starts_with("/Users/")
        {
            Some(self.data_dir.join(stripped))
        } else {
            None
        }
    }

    pub fn stat(&mut self, cwd: &str, raw_path: &str, follow_symlink: bool) -> Result<GuestStat, i32> {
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
            "/dev/null" | "/dev/zero" | "/dev/urandom" | "/dev/random" | "/dev/tty"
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
            let mode = if md.is_dir() {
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
                size: md.len(),
                bsd_flags: 0,
                symlink_target: None,
            });
        }

        // 3. Check `fsmeta.bin` index
        if let Some(entry) = self.index.lookup(&canonical).cloned() {
            let (dev, ino) = self.intern_ino(GUEST_DEV_ROOTFS, &canonical);
            let host_path = if entry.host_rel_path.is_empty() {
                if canonical == "/" {
                    Some(self.rootfs_dir.clone())
                } else {
                    None
                }
            } else {
                Some(self.rootfs_dir.join(&entry.host_rel_path))
            };
            return Ok(GuestStat {
                canonical_path: canonical,
                host_path,
                dev,
                ino,
                mode: entry.mode,
                uid: entry.uid,
                gid: entry.gid,
                size: entry.size,
                bsd_flags: entry.bsd_flags as u32,
                symlink_target: if entry.is_symlink() {
                    Some(entry.symlink_target)
                } else {
                    None
                },
            });
        }

        // 4. Direct host fallback inside `rootfs/` (for files present on disk without fsmeta entry)
        let rel = canonical.trim_start_matches('/');
        let direct = if rel.is_empty() {
            self.rootfs_dir.clone()
        } else {
            self.rootfs_dir.join(rel)
        };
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
        let (_, parent_ino) = self.intern_ino(st.dev, &parent);
        entries.insert(
            "..".to_string(),
            GuestDirEntry {
                name: "..".to_string(),
                ino: parent_ino,
                d_type: DT_DIR,
            },
        );

        // 1. Entries from fsmeta.bin
        if let Some(indices) = self.children.get(&dir).cloned() {
            for idx in indices {
                let e = &self.index.entries[idx];
                let name = basename_of(&e.guest_path).to_string();
                let (_, ino) = self
                    .path_to_ino
                    .get(&e.guest_path)
                    .copied()
                    .unwrap_or((GUEST_DEV_ROOTFS, idx as u64 + 2));
                let d_type = mode_to_dtype(e.mode);
                entries.insert(name.clone(), GuestDirEntry { name, ino, d_type });
            }
        }

        // 2. Fallback / overlay entries from host Data/ or rootfs/ directory
        let mut scan_dirs = Vec::new();
        if let Some(overlay_dir) = self.data_overlay_host_path(&dir)
            && overlay_dir.is_dir()
        {
            scan_dirs.push((GUEST_DEV_DATA, overlay_dir));
        }
        if entries.len() <= 2
            && let Some(host_dir) = st.host_path
            && host_dir.is_dir()
        {
            scan_dirs.push((GUEST_DEV_ROOTFS, host_dir));
        }

        for (dev, host_dir) in scan_dirs {
            if let Ok(rd) = fs::read_dir(host_dir) {
                for item in rd.flatten() {
                    let name = item.file_name().to_string_lossy().into_owned();
                    if entries.contains_key(&name) {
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
                            } else if ft.is_symlink() {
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

fn basename_of(path: &str) -> &str {
    match path.rfind('/') {
        Some(idx) => &path[idx + 1..],
        None => path,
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
