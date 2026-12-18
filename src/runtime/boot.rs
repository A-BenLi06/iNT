//! The default boot profile restricts PID 1's view of the system jobs to
//! the core daemons. Each additional service needs a separate host worker.
//! Keep the registry and the fallback directory scan consistent, without
//! modifying the prepared firmware or the view seen by client processes.
use super::{EINVAL, GuestDirEntry, files::errno};
use plist::Value;
use std::fs::File;
use std::io::Seek;

const REGISTRY: &str = "/System/Library/xpc/launchd.plist";
const NOTIFYD: &str = "com.apple.notifyd";
const NOTIFYD_PLIST: &str = "/System/Library/LaunchDaemons/com.apple.notifyd.plist";
const CORE: &[&str] = &[NOTIFYD, "com.apple.configd", "com.apple.opendirectoryd"];

// The normal OS installer populates the local directory node. An extracted
// System volume only contains its template. Never merge into a populated
// node, as records may have been deliberately changed or removed.
pub(super) fn prepare_data(vfs: &crate::vfs::GuestVfs) -> std::io::Result<()> {
    use std::fs;
    // The unlocked search policies are read from the writable volume.
    let prefs = vfs
        .data_dir
        .join("Library/Preferences/OpenDirectory/Configurations");
    fs::create_dir_all(&prefs)?;
    for name in ["Search.plist", "Contacts.plist"] {
        let src = vfs
            .rootfs_dir
            .join("System/Library/OpenDirectory/Configurations")
            .join(name);
        if src.is_file() && !prefs.join(name).try_exists()? {
            std::io::copy(
                &mut File::open(src)?,
                &mut File::create_new(prefs.join(name))?,
            )?;
        }
    }
    let db = vfs.data_dir.join("private/var/db");
    fs::create_dir_all(db.join("timezone"))?;
    let local = db.join("dslocal/nodes/Default");
    let template = vfs
        .rootfs_dir
        .join("System/Library/DirectoryServices/DefaultLocalDB/Default");
    let kinds = ["users", "groups"];
    let mut populated = false;
    for kind in kinds {
        fs::create_dir_all(local.join(kind))?;
        populated |= fs::read_dir(local.join(kind))?
            .next()
            .transpose()?
            .is_some();
    }
    if populated {
        return Ok(());
    }
    if !template.is_dir() {
        return Ok(());
    }
    for kind in kinds {
        for entry in fs::read_dir(template.join(kind))? {
            let entry = entry?;
            if entry.file_type()?.is_file()
                && entry.path().extension().is_some_and(|ext| ext == "plist")
            {
                let mut dest = File::create_new(local.join(kind).join(entry.file_name()))?;
                std::io::copy(&mut File::open(entry.path())?, &mut dest)?;
            }
        }
    }
    Ok(())
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) enum Profile {
    Core,
    Unfiltered,
}

impl Profile {
    pub(super) fn for_process(pid: u32, executable: &str) -> Self {
        if pid == 1 && executable == "/sbin/launchd" {
            Self::Core
        } else {
            Self::Unfiltered
        }
    }

    pub(super) fn filter_directory(self, path: &str, entries: &mut Vec<GuestDirEntry>) {
        if self == Self::Core && path.ends_with("/LaunchDaemons") {
            entries.retain(|e| {
                matches!(e.name.as_str(), "." | "..")
                    || e.name
                        .strip_suffix(".plist")
                        .is_some_and(|label| CORE.contains(&label))
            });
        }
    }

    pub(super) fn open(self, path: &str, file: File, size: &mut u64) -> Result<File, i32> {
        if self != Self::Core || !matches!(path, REGISTRY | NOTIFYD_PLIST) {
            return Ok(file);
        }
        let mut plist = Value::from_reader(file).map_err(|_| EINVAL)?;
        let root = plist.as_dictionary_mut().ok_or(EINVAL)?;
        if path == REGISTRY {
            let jobs = root
                .get_mut("LaunchDaemons")
                .and_then(Value::as_dictionary_mut)
                .ok_or(EINVAL)?;
            jobs.retain(|_, job| job.as_dictionary_mut().is_some_and(core_job));
        } else if !core_job(root) {
            return Err(EINVAL);
        }
        let mut view = tempfile::tempfile().map_err(errno)?;
        plist.to_writer_binary(&mut view).map_err(|_| EINVAL)?;
        *size = view.stream_position().map_err(errno)?;
        view.rewind().map_err(errno)?;
        Ok(view)
    }
}

fn core_job(job: &mut plist::Dictionary) -> bool {
    match job.get("Label").and_then(Value::as_string) {
        // Start this normally demand-driven job even on a headless boot.
        Some(NOTIFYD) => {
            job.insert("RunAtLoad".into(), true.into());
            true
        }
        Some(label) => CORE.contains(&label),
        None => false,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use plist::Dictionary;

    fn view(path: &str, source: &Value) -> Value {
        let original = tempfile::NamedTempFile::new().unwrap();
        source.to_file_binary(original.path()).unwrap();
        let mut size = 0;
        let file = Profile::Core
            .open(path, original.reopen().unwrap(), &mut size)
            .unwrap();
        assert_eq!(file.metadata().unwrap().len(), size);
        assert_eq!(Value::from_file(original.path()).unwrap(), *source);
        Value::from_reader(file).unwrap()
    }

    #[test]
    fn search_policy_is_visible_in_guest_and_preserves_edits() {
        use std::fs;
        let tmp = tempfile::tempdir().unwrap();
        let mut vfs = crate::vfs::GuestVfs::empty_at(tmp.path());
        let dir = vfs
            .rootfs_dir
            .join("System/Library/OpenDirectory/Configurations");
        fs::create_dir_all(&dir).unwrap();
        fs::write(dir.join("Search.plist"), b"default").unwrap();
        prepare_data(&vfs).unwrap();
        let policy = vfs
            .stat(
                "/",
                "/Library/Preferences/OpenDirectory/Configurations//Search.plist",
                true,
            )
            .unwrap()
            .host_path
            .unwrap();
        assert_eq!(fs::read(&policy).unwrap(), b"default");
        fs::write(&policy, b"edited").unwrap();
        prepare_data(&vfs).unwrap();
        assert_eq!(fs::read(&policy).unwrap(), b"edited");
        assert_eq!(fs::read(dir.join("Search.plist")).unwrap(), b"default");
    }

    #[test]
    fn seed_empty_directory_node_only_once() {
        use std::fs;
        let tmp = tempfile::tempdir().unwrap();
        let vfs = crate::vfs::GuestVfs::empty_at(tmp.path());
        let template = vfs
            .rootfs_dir
            .join("System/Library/DirectoryServices/DefaultLocalDB/Default");
        for kind in ["users", "groups"] {
            fs::create_dir_all(template.join(kind)).unwrap();
            fs::write(template.join(kind).join("test.plist"), b"default").unwrap();
        }
        prepare_data(&vfs).unwrap();
        let node = vfs.data_dir.join("private/var/db/dslocal/nodes/Default");
        let user = node.join("users/test.plist");
        let group = node.join("groups/test.plist");
        assert_eq!(fs::read(&user).unwrap(), b"default");
        fs::write(&user, b"edited").unwrap();
        fs::remove_file(&group).unwrap();
        prepare_data(&vfs).unwrap();
        assert_eq!(fs::read(&user).unwrap(), b"edited");
        assert!(!group.exists());
    }

    #[test]
    fn core_registry_matches_directory_and_preserves_other_settings() {
        let mut jobs = Dictionary::new();
        let mut entries = Vec::new();
        for label in CORE.iter().copied().chain(["com.apple.extra"]) {
            let name = format!("{label}.plist");
            let mut job = Dictionary::new();
            job.insert("Label".into(), label.into());
            jobs.insert(name.clone(), job.into());
            entries.push(GuestDirEntry {
                name,
                ino: 1,
                d_type: crate::vfs::DT_REG,
            });
        }
        let notifyd = view(NOTIFYD_PLIST, &jobs["com.apple.notifyd.plist"]);
        let mut registry = Dictionary::new();
        registry.insert("LaunchDaemons".into(), jobs.into());
        registry.insert("Other".into(), "untouched".into());
        let filtered = view(REGISTRY, &registry.into());
        let filtered = filtered.as_dictionary().unwrap();
        assert_eq!(filtered["Other"].as_string(), Some("untouched"));
        let jobs = filtered["LaunchDaemons"].as_dictionary().unwrap();
        Profile::Core.filter_directory("/System/Library/LaunchDaemons", &mut entries);
        assert_eq!(jobs.len(), CORE.len());
        assert_eq!(entries.len(), jobs.len());
        for entry in entries {
            let job = &jobs[&entry.name];
            if entry.name == "com.apple.notifyd.plist" {
                assert_eq!(job, &notifyd);
                assert_eq!(
                    job.as_dictionary().unwrap()["RunAtLoad"].as_boolean(),
                    Some(true)
                );
            } else {
                assert!(!job.as_dictionary().unwrap().contains_key("RunAtLoad"));
            }
        }
    }

    #[test]
    fn only_the_init_image_gets_the_boot_profile() {
        assert_eq!(Profile::for_process(1, "/sbin/launchd"), Profile::Core);
        assert_eq!(
            Profile::for_process(101, "/sbin/launchd"),
            Profile::Unfiltered
        );
        assert_eq!(Profile::for_process(1, "/bin/sh"), Profile::Unfiltered);
    }
}
