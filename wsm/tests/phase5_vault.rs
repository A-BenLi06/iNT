//! Real Darwin traps with an isolated Data directory and synthetic dyld.
#![cfg(all(windows, target_arch = "x86_64"))]
mod support;
use std::fs;
use support::{Fixture, trap};
use wsm::runtime::DarwinProcess;

fn call(p: &mut DarwinProcess, number: i32, args: &[u64]) -> Result<u64, i32> {
    let value = trap(p, number, args);
    if p.ctx.nzcv & (1 << 29) == 0 {
        Ok(value as u64)
    } else {
        Err(value)
    }
}

const PARENT: &str = "/private/var/folders/zz/zyxvpxvq6csfxvn_n0000000000000/0";
const CLASS: &str = "com.apple.LaunchServices.dv";

#[test]
fn unsigned_root_cannot_grant_a_storage_class() {
    let fixture = Fixture::new();
    let mut p = fixture.spawn("/").unwrap();
    let buf = p.loaded.initial_sp - 4096;
    assert!(p.vm.guest_write_bytes(buf, b"/tmp\0"));
    let fd = call(&mut p, 5, &[buf, 0, 0]).unwrap();
    assert!(p.vm.write_u64(buf, fd));
    assert!(p.vm.write_u64(buf + 8, buf + 64));
    assert!(p.vm.guest_write_bytes(buf + 64, format!("{CLASS}\0").as_bytes()));
    assert!(p.vm.guest_write_bytes(buf + 128, b"Sandbox\0"));
    assert_eq!(call(&mut p, 381, &[buf + 128, 0x105, buf]), Err(13));
    assert_eq!(call(&mut p, 35, &[fd, 0x80]), Err(13));
    assert!(p.vm.guest_write_bytes(buf, format!("{PARENT}/{CLASS}\0").as_bytes()));
    assert_eq!(call(&mut p, 136, &[buf, 0o700]), Err(13));
}

#[test]
#[ignore = "requires a prepared runtime with lsd and its matching static trust cache"]
fn verified_storage_grant_is_private_and_cannot_be_transferred() {
    let fixture = Fixture::new();
    let runtime = std::path::PathBuf::from(
        std::env::var_os("WSM_RUNTIME_DIR").unwrap_or_else(|| "runtime-out".into()),
    );
    for file in ["StaticTrustCache.bin", "manifest.json"] {
        fs::copy(runtime.join(file), fixture.0.join(file)).unwrap();
    }
    fs::copy(
        runtime.join("rootfs/usr/libexec/lsd"),
        fixture.0.join("rootfs/bin/testprog"),
    )
    .unwrap();
    let mut p = fixture.spawn("/").unwrap();
    assert_eq!(p.vfs.data_dir, fixture.0.join("Data"));
    fs::create_dir_all(p.vfs.data_overlay_host_path(PARENT).unwrap()).unwrap();
    let buf = p.loaded.initial_sp - 4096;
    let dir = format!("{PARENT}/{CLASS}");
    assert!(p.vm.guest_write_bytes(buf, format!("{dir}\0").as_bytes()));
    assert_eq!(call(&mut p, 136, &[buf, 0o700]), Ok(0));
    let fd = call(&mut p, 5, &[buf, 0x60100000, 0]).unwrap();
    assert_eq!(call(&mut p, 35, &[fd, 0x80]), Err(13));
    assert!(p.vm.write_u64(buf, fd));
    assert!(p.vm.write_u64(buf + 8, buf + 64));
    assert!(p.vm.guest_write_bytes(buf + 64, format!("{CLASS}\0").as_bytes()));
    assert!(p.vm.guest_write_bytes(buf + 128, b"Sandbox\0"));
    assert_eq!(call(&mut p, 381, &[buf + 128, 0x105, buf]), Ok(0));
    assert_eq!(call(&mut p, 35, &[fd, 0x80]), Ok(0));
    assert_eq!(call(&mut p, 339, &[fd, buf]), Ok(0));
    assert_eq!(p.vm.read_u32(buf + 116), Some(0x80));
    assert!(p.vm.guest_write_bytes(buf, b"database\0"));
    let file = call(&mut p, 463, &[fd, buf, 0x202, 0o600]).unwrap();
    assert_eq!(call(&mut p, 430, &[file, buf + 128]), Err(22));
    assert!(p.vm.guest_write_bytes(buf + 128, b"/tmp/database\0"));
    assert_eq!(
        call(&mut p, 465, &[fd, buf, (-2i64) as u64, buf + 128]),
        Err(1)
    );
    let mut guest = fixture.spawn("/").unwrap();
    assert_eq!(guest.vfs.stat("/", &dir, true).unwrap().bsd_flags, 0x80);
    fs::write(fixture.0.join("StaticTrustCache.bin"), []).unwrap();
    let mut denied = fixture.spawn("/").unwrap();
    assert_eq!(denied.vfs.stat("/", &dir, true).unwrap_err(), 13);
}
