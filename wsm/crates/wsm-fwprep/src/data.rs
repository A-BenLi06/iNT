use std::fs;
use std::path::Path;

use plist::{Dictionary, Value};

use crate::error::Result;

/// Hardware-specific or unsupported macOS launchd services disabled in WSM's initial Data volume.
pub const DEFAULT_DISABLED_SERVICES: &[&str] = &[
    "com.apple.biometrickitd",
    "com.apple.biomed",
    "com.apple.sep.storage",
    "com.apple.wifid",
    "com.apple.airportd",
    "com.apple.bluetoothd",
    "com.apple.watchdogd",
    "com.apple.thermalmonitord",
    "com.apple.powerd",
    "com.apple.nfcd",
    "com.apple.corebrightnessd",
];

#[derive(Debug, Clone)]
pub struct DataInitReport {
    pub created_dirs: usize,
    pub disabled_services: usize,
}

/// Initialize the writable macOS `Data/` volume tree, launchd `overrides.plist` / `disabled.plist`,
/// and baseline `com.apple.windowserver.plist` preferences.
pub fn init_data_volume(data_dir: impl AsRef<Path>, board: &str) -> Result<DataInitReport> {
    let data_dir = data_dir.as_ref();

    let subdirs = [
        "private/var/db/launchd.db/com.apple.launchd",
        "private/var/run",
        "private/var/db/timezone",
        "private/var/db/dslocal/nodes/Default/users",
        "private/var/db/dslocal/nodes/Default/groups",
        "private/var/tmp",
        "private/var/log",
        "private/var/folders",
        "private/tmp",
        "Users/wsm/Desktop",
        "Users/wsm/Documents",
        "Users/wsm/Library/Preferences",
        "Library/Preferences",
    ];

    for rel in &subdirs {
        fs::create_dir_all(data_dir.join(rel))?;
    }

    // 1. launchd overrides.plist (nested dict: service -> { "Disabled": true })
    let mut overrides = Dictionary::new();
    let mut disabled_flat = Dictionary::new();
    for &svc in DEFAULT_DISABLED_SERVICES {
        let mut entry = Dictionary::new();
        entry.insert("Disabled".into(), Value::Boolean(true));
        overrides.insert(svc.into(), Value::Dictionary(entry));
        disabled_flat.insert(svc.into(), Value::Boolean(true));
    }

    let launchd_db = data_dir.join("private/var/db/launchd.db/com.apple.launchd");
    plist::to_file_xml(
        launchd_db.join("overrides.plist"),
        &Value::Dictionary(overrides),
    )?;
    plist::to_file_xml(
        launchd_db.join("disabled.plist"),
        &Value::Dictionary(disabled_flat),
    )?;

    // 2. Baseline WindowServer preferences (single-plane BGRA8 1920x1080 virtual display)
    let mut ws_prefs = Dictionary::new();
    ws_prefs.insert("WSMTargetBoard".into(), Value::String(board.to_string()));
    ws_prefs.insert("DisplayWidth".into(), Value::Integer(1920.into()));
    ws_prefs.insert("DisplayHeight".into(), Value::Integer(1080.into()));
    ws_prefs.insert("PixelFormat".into(), Value::String("BGRA".into()));
    ws_prefs.insert("EnableMetal".into(), Value::Boolean(false));

    plist::to_file_xml(
        data_dir.join("Library/Preferences/com.apple.windowserver.plist"),
        &Value::Dictionary(ws_prefs),
    )?;

    Ok(DataInitReport {
        created_dirs: subdirs.len(),
        disabled_services: DEFAULT_DISABLED_SERVICES.len(),
    })
}
