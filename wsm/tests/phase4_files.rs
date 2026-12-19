//! Exercise real BSD traps through the synthetic ARM64 entry.
#![cfg(all(windows, target_arch = "x86_64"))]
mod support;

use std::fs;
use support::{Fixture, trap};
use wsm::runtime::DarwinProcess;
use wsm::vfs::{GUEST_DEV_DATA, GUEST_DEV_ROOTFS};

fn call(p: &mut DarwinProcess, number: i32, args: &[u64]) -> Result<u64, i32> {
    let result = trap(p, number, args);
    if p.ctx.nzcv & (1 << 29) != 0 {
        Err(result)
    } else {
        Ok(result as u64)
    }
}

#[test]
fn guarded_writes_preserve_offset_for_positioned_io() {
    let fixture = Fixture::new();
    let mut p = fixture.spawn("/").unwrap();
    let path = p.loaded.initial_sp - 2048;
    let guard = path + 64;
    let iov = path + 128;
    assert!(p.vm.guest_write_bytes(path, b"/tmp/guarded\0"));
    assert!(p.vm.write_u64(guard, 42));
    let fd = call(&mut p, 441, &[path, guard, 31, 0x302, 0o600]).unwrap();
    assert!(p.vm.guest_write_bytes(path, b"abcd"));
    assert_eq!(call(&mut p, 485, &[fd, guard, path, 1]), Ok(1));
    assert_eq!(call(&mut p, 486, &[fd, guard, path + 2, 2, 2]), Ok(2));
    assert!(p.vm.write_u64(iov, path + 1));
    assert!(p.vm.write_u64(iov + 8, 1));
    assert_eq!(call(&mut p, 487, &[fd, guard, iov, 1]), Ok(1));
    assert_eq!(call(&mut p, 442, &[fd, guard]), Ok(0));
    assert_eq!(
        fs::read(fixture.0.join("Data/private/tmp/guarded")).unwrap(),
        b"abcd"
    );
}

#[test]
fn posix_shm_is_shared_until_unlinked_and_survives_close() {
    use wsm::ipc::Client;
    use wsm::session::Session;
    let fixture = Fixture::new();
    let session = Session::start(env!("CARGO_BIN_EXE_wsm-sessiond")).unwrap();
    let mut a = fixture.spawn("/").unwrap();
    let mut b = fixture.spawn("/").unwrap();
    let name = a.loaded.initial_sp - 2048;
    for worker in [&mut a, &mut b] {
        worker.ipc = Client::connect(session.connect().unwrap()).unwrap();
        assert!(worker.vm.guest_write_bytes(name, b"notify-shm\0"));
    }
    let fd = call(&mut a, 266, &[name, 0xa02, 0o644]).unwrap();
    assert_eq!(call(&mut b, 266, &[name, 0xa02, 0o644]), Err(17));
    let read = call(&mut b, 266, &[name, 0, 0]).unwrap();
    assert_eq!(call(&mut a, 201, &[fd, 2048]), Ok(0));
    let map = |p: &mut DarwinProcess, fd: u64, prot: u64| {
        call(p, 197, &[0, 2048, prot, 1, fd, 0]).map(|_| p.ctx.x[0])
    };
    let write_va = map(&mut a, fd, 3).unwrap();
    assert_eq!(map(&mut b, read, 3), Err(13));
    let read_va = map(&mut b, read, 1).unwrap();
    assert_eq!(call(&mut a, 267, &[name]), Ok(0));
    assert_eq!(call(&mut b, 266, &[name, 0, 0]), Err(2));
    assert_eq!(call(&mut a, 6, &[fd]), Ok(0));
    assert_eq!(call(&mut b, 6, &[read]), Ok(0));
    assert!(a.vm.write_u32(write_va, 0xabcd));
    assert_eq!(b.vm.read_u32(read_va), Some(0xabcd));
    assert!(!b.vm.guest_write_bytes(read_va, &[0]));
}

#[test]
fn console_writes_guest_diagnostics_to_stderr() {
    let fixture = Fixture::new();
    let mut p = fixture.spawn("/").unwrap();
    let path = p.loaded.initial_sp - 2048;
    assert!(p.vm.guest_write_bytes(path, b"/dev/console\0"));
    let fd = call(&mut p, 5, &[path, 0x20001, 0]).unwrap();
    assert!(p.vm.guest_write_bytes(path, b"diagnostic\n"));
    assert_eq!(call(&mut p, 4, &[fd, path, 11]), Ok(11));
    let iov = path + 256;
    assert!(p.vm.write_u64(iov, path));
    assert!(p.vm.write_u64(iov + 8, 10));
    assert!(p.vm.write_u64(iov + 16, path + 10));
    assert!(p.vm.write_u64(iov + 24, 1));
    assert_eq!(call(&mut p, 412, &[fd, iov, 2]), Ok(11));
    assert_eq!(p.stderr_buf, b"diagnostic\ndiagnostic\n");
    assert!(p.stdout_buf.is_empty());
    assert_eq!(call(&mut p, 339, &[fd, path]), Ok(0));
    assert_eq!(p.vm.read_u32(path), Some(wsm::vfs::GUEST_DEV_DEVFS));
}

#[test]
fn spawn_inherits_the_open_file_even_when_its_name_is_reused() {
    let fixture = Fixture::new();
    let old = fixture.0.join("Data/private/tmp/open");
    let moved = old.with_file_name("moved");
    fs::write(&old, b"abc").unwrap();
    let base = wsm::loader::DEFAULT_EXE_BASE;
    let image = support::build_synthetic_macho64(
        base,
        &[
            0xd280_0060, // mov x0, #3
            0x1000_00c1, // adr x1, .+24
            0xd280_0022, // mov x2, #1
            0xd280_0090, // mov x16, #4
            0xd400_1001, // write(3, "!", 1)
            0xd280_0030, // mov x16, #1
            0xd400_1001, // exit(bytes_written)
            0x21,
        ],
        None,
        Some(base + 0x1000),
    );
    fs::write(fixture.0.join("rootfs/bin/write"), image).unwrap();
    let mut p = fixture.spawn("/").unwrap();
    let path = p.loaded.initial_sp - 2048;
    let pidp = path + 128;
    let status = path + 160;
    assert!(p.vm.guest_write_bytes(path, b"/tmp/open\0"));
    assert_eq!(call(&mut p, 5, &[path, 2, 0]), Ok(3));
    assert_eq!(call(&mut p, 199, &[3, 1, 0]), Ok(1));
    fs::rename(&old, &moved).unwrap();
    fs::write(&old, b"xyz").unwrap();
    assert!(p.vm.guest_write_bytes(path, b"/bin/write\0"));
    assert_eq!(call(&mut p, 244, &[pidp, path, 0, 0, 0]), Ok(0));
    let pid = p.vm.read_u32(pidp).unwrap() as u64;
    assert_eq!(call(&mut p, 7, &[pid, status, 0, 0]), Ok(pid));
    assert_eq!(p.vm.read_u32(status), Some(1 << 8));
    assert_eq!(call(&mut p, 199, &[3, 0, 1]), Ok(2));
    assert_eq!(fs::read(moved).unwrap(), b"a!c");
    assert_eq!(fs::read(old).unwrap(), b"xyz");
}

#[test]
fn fileport_follows_moved_right_across_worker_exit() {
    use std::process::Command;
    use wsm::{ipc::Client, session::Session};
    const WORKER: &str = "WSM_TEST_FILEPORT_SENDER";
    if let Some(dir) = std::env::var_os(WORKER) {
        let mut p = DarwinProcess::spawn(dir.as_ref(), "/", "/bin/testprog", &[], &[], true, false)
            .unwrap();
        let path = p.loaded.initial_sp - 2048;
        let msg = path + 128;
        assert!(p.vm.guest_write_bytes(path, b"/tmp/old\0"));
        let fd = call(&mut p, 5, &[path, 2, 0]).unwrap();
        let before = p.ipc.stats().unwrap().ports;
        assert_eq!(call(&mut p, 430, &[fd, 0]), Err(14));
        assert_eq!(p.ipc.stats().unwrap().ports, before);
        let dest = p.ipc.lookup("fileport-test").unwrap();
        assert!(p.vm.guest_write_bytes(msg, &[0; 40]));
        assert!(p.vm.write_u32(msg, 0x8000_0013));
        assert!(p.vm.write_u32(msg + 4, 40));
        assert!(p.vm.write_u32(msg + 8, dest));
        assert!(p.vm.write_u32(msg + 24, 1));
        assert!(p.vm.guest_write_bytes(msg + 38, &[17])); // MOVE_SEND
        assert_eq!(call(&mut p, 430, &[fd, msg + 28]), Ok(0));
        // Seek after export. A reopened path or a copied offset would be wrong.
        assert_eq!(call(&mut p, 199, &[fd, 2, 0]), Ok(2));
        assert_eq!(p.ipc.mach_msg(&mut p.vm, msg, 40, 0, 0, 0, 1, 0), 0);
        assert_eq!(call(&mut p, 6, &[fd]), Ok(0));
        return;
    }
    let fixture = Fixture::new();
    let old = fixture.0.join("Data/private/tmp/old");
    let moved = old.with_file_name("moved");
    fs::write(&old, b"hello").unwrap();
    let session = Session::start(env!("CARGO_BIN_EXE_wsm-sessiond")).unwrap();
    let mut p = fixture.spawn("/").unwrap();
    p.ipc = Client::connect(session.connect().unwrap()).unwrap();
    let receive = p.ipc.allocate(1).unwrap();
    assert_eq!(p.ipc.publish("fileport-test", receive), 0);
    assert_eq!(call(&mut p, 431, &[receive as u64]), Err(22));
    let baseline = p.ipc.stats().unwrap();
    let mut cmd = Command::new(std::env::current_exe().unwrap());
    let status = session
        .configure(&mut cmd)
        .args(["--exact", "fileport_follows_moved_right_across_worker_exit"])
        .env(WORKER, &fixture.0)
        .status()
        .unwrap();
    assert!(status.success());
    fs::rename(&old, &moved).unwrap();
    fs::write(&old, b"other").unwrap();
    let msg = p.loaded.initial_sp - 2048;
    assert_eq!(
        p.ipc
            .mach_msg(&mut p.vm, 0, 0, msg, 128, receive, 0x102, 1000),
        0
    );
    let name = p.vm.read_u32(msg + 28).unwrap();
    let fd = call(&mut p, 431, &[name as u64]).unwrap();
    assert_eq!(call(&mut p, 92, &[fd, 50, msg]), Ok(0));
    assert_eq!(p.vm.read_cstring(msg, 256).unwrap(), "/private/tmp/moved");
    assert_eq!(call(&mut p, 92, &[fd, 1]), Ok(1));
    assert_eq!(p.ipc.deallocate(name), 0);
    assert_eq!(call(&mut p, 431, &[name as u64]), Err(22));
    assert_eq!(call(&mut p, 3, &[fd, msg, 3]), Ok(3));
    let mut got = [0; 3];
    assert!(p.vm.read_bytes(msg, &mut got));
    assert_eq!(&got, b"llo");
    assert_eq!(call(&mut p, 4, &[fd, msg, 3]), Ok(3));
    assert_eq!(fs::read(moved).unwrap(), b"hellollo");
    assert_eq!(fs::read(old).unwrap(), b"other");
    assert_eq!(p.ipc.stats().unwrap(), baseline);
}

#[test]
fn guest_files_preserve_offsets_flags_and_object_identity() {
    let fixture = Fixture::new();
    let mut p = fixture.spawn("/").unwrap();
    let path = p.loaded.initial_sp - 2048;
    let dest = path + 128;
    let out = path + 256;
    let attrs = path + 512;
    let data = path + 640;
    assert!(p.vm.guest_write_bytes(path, b"/tmp/test\0"));
    assert!(p.vm.guest_write_bytes(dest, b"/tmp/moved\0"));
    assert!(p.vm.guest_write_bytes(data, b"abc"));
    // O_CLOEXEC | O_CREAT | O_EXCL | O_RDWR.
    let fd = call(&mut p, 5, &[path, 0x0100_0a02, 0o600]).unwrap();
    assert_eq!(call(&mut p, 5, &[path, 0xa02, 0o600]), Err(17));
    assert_eq!(call(&mut p, 92, &[fd, 1]), Ok(1));
    assert_eq!(call(&mut p, 92, &[fd, 3]), Ok(2));
    let dup = call(&mut p, 41, &[fd]).unwrap();
    assert_eq!(call(&mut p, 92, &[dup, 1]), Ok(0));
    assert_eq!(call(&mut p, 4, &[fd, data, 3]), Ok(3));
    assert_eq!(call(&mut p, 154, &[dup, data, 1, 1]), Ok(1));
    assert_eq!(call(&mut p, 199, &[dup, 0, 1]), Ok(3));
    assert_eq!(call(&mut p, 339, &[fd, out]), Ok(0));
    assert_eq!(p.vm.read_u64(out + 96), Some(3));
    let ino = p.vm.read_u64(out + 8).unwrap();
    assert_eq!(call(&mut p, 128, &[path, dest]), Ok(0));
    assert_eq!(call(&mut p, 92, &[dup, 50, out]), Ok(0));
    assert_eq!(p.vm.read_cstring(out, 256).unwrap(), "/private/tmp/moved");
    assert_eq!(
        fs::read(fixture.0.join("Data/private/tmp/moved")).unwrap(),
        b"aac"
    );
    // ATTR_CMN_NAME, FSID, FILEID, FULLPATH, ATTR_FILE_DATALENGTH.
    assert!(p.vm.guest_write_bytes(attrs, &[0; 24]));
    assert!(p.vm.write_u32(attrs, 5));
    assert!(p.vm.write_u32(attrs + 4, 0x0a00_0005));
    assert!(p.vm.write_u32(attrs + 16, 0x200));
    for (num, arg) in [(220, dest), (228, fd)] {
        assert_eq!(call(&mut p, num, &[arg, attrs, out, 256, 0]), Ok(0));
        assert_eq!(p.vm.read_u32(out + 12), Some(GUEST_DEV_DATA));
        assert_eq!(p.vm.read_u64(out + 20), Some(ino));
        assert_eq!(p.vm.read_u64(out + 36), Some(3));
        for (pos, text) in [(out + 4, "moved"), (out + 28, "/private/tmp/moved")] {
            let offset = p.vm.read_u32(pos).unwrap() as u64;
            assert_eq!(p.vm.read_cstring(pos + offset, 128).unwrap(), text);
            assert_eq!(p.vm.read_u32(pos + 4), Some(text.len() as u32 + 1));
        }
    }
    assert_eq!(call(&mut p, 427, &[data, 4, out + 12, ino]), Err(34));
    assert_eq!(call(&mut p, 427, &[data, 256, out + 12, ino]), Ok(19));
    assert_eq!(p.vm.read_cstring(data, 256).unwrap(), "/private/tmp/moved");
    assert_eq!(call(&mut p, 6, &[fd]), Ok(0));
    assert_eq!(call(&mut p, 6, &[dup]), Ok(0));
    assert_eq!(call(&mut p, 10, &[dest]), Ok(0));
    assert_eq!(call(&mut p, 427, &[data, 256, out + 12, ino]), Err(2));
}

#[test]
fn volume_enumeration_matches_statfs_and_directory_attributes() {
    use wsm::vfs::{GUEST_DEV_DEVFS, GUEST_DEV_PREBOOT};
    let fixture = Fixture::new();
    fs::create_dir_all(fixture.0.join("rootfs/System/Volumes/Preboot")).unwrap();
    let mut p = fixture.spawn("/").unwrap();
    let path = p.loaded.initial_sp - 2048;
    let list = path + 128;
    let out = path - 12288;
    let stride = 2168;
    assert_eq!(call(&mut p, 347, &[0, 0, 2]), Ok(4));
    assert_eq!(call(&mut p, 347, &[out, stride - 1, 2]), Ok(0));
    assert_eq!(call(&mut p, 347, &[out, stride + 100, 2]), Ok(1));
    assert_eq!(call(&mut p, 347, &[1, stride, 2]), Err(14));
    assert_eq!(call(&mut p, 347, &[out, u64::MAX, 2]), Err(22));
    assert_eq!(call(&mut p, 347, &[out, 4 * stride, 2]), Ok(4));
    for (index, dev) in [
        GUEST_DEV_ROOTFS,
        GUEST_DEV_DEVFS,
        GUEST_DEV_DATA,
        GUEST_DEV_PREBOOT,
    ]
    .into_iter()
    .enumerate()
    {
        let entry = out + index as u64 * stride;
        assert_eq!(p.vm.read_u32(entry + 48), Some(dev));
        assert_eq!(
            p.vm.read_u32(entry + 2136),
            Some(u32::from(dev == GUEST_DEV_DATA))
        );
    }
    assert!(p.vm.guest_write_bytes(list, &[0; 24]));
    assert!(p.vm.write_u32(list, 5));
    assert!(p.vm.write_u32(list + 12, 4));
    for (name, expected) in [
        ("/\0", 1),
        ("/System\0", 0),
        ("/System/Volumes/Preboot\0", 1),
        ("/dev\0", 1),
    ] {
        assert!(p.vm.guest_write_bytes(path, name.as_bytes()));
        assert_eq!(call(&mut p, 220, &[path, list, out, 8, 0]), Ok(0));
        assert_eq!(p.vm.read_u32(out + 4), Some(expected));
    }
    assert!(p.vm.guest_write_bytes(path, b"/\0"));
    assert!(p.vm.write_u32(list + 12, 0));
    assert!(p.vm.write_u32(list + 8, 0xc000_0000));
    assert_eq!(call(&mut p, 220, &[path, list, out, 44, 0x20]), Ok(0));
    assert_eq!(p.vm.read_u32(out), Some(44));
    assert_ne!(p.vm.read_u32(out + 8).unwrap() & 0x20000, 0);
    assert!(p.vm.write_u32(list + 8, 0x8002_4000));
    assert_eq!(call(&mut p, 220, &[path, list, out, 40, 0]), Ok(0));
    assert_eq!(p.vm.read_u32(out), Some(40));
    assert_eq!(p.vm.read_u32(out + 4), Some(0x5001));
    assert_eq!(p.vm.read_u32(out + 12), Some(2));
    assert_eq!(p.vm.read_u32(out + 28), Some(2));
}

#[test]
fn preboot_has_a_separate_read_only_volume_identity() {
    use wsm::vfs::GUEST_DEV_PREBOOT;
    let fixture = Fixture::new();
    fs::create_dir_all(fixture.0.join("rootfs/System/Volumes/Preboot")).unwrap();
    let mut p = fixture.spawn("/").unwrap();
    let path = p.loaded.initial_sp - 2048;
    let out = path - 4096;
    assert!(p.vm.guest_write_bytes(path, b"/System/Volumes/Preboot/\0"));
    assert_eq!(call(&mut p, 345, &[path, out]), Ok(0));
    assert_eq!(p.vm.read_u32(out + 48), Some(GUEST_DEV_PREBOOT));
    assert_eq!(p.vm.read_u32(out + 64), Some(0x1001));
    assert_eq!(
        p.vm.read_cstring(out + 88, 1024).unwrap(),
        "/System/Volumes/Preboot"
    );
    assert_eq!(call(&mut p, 338, &[path, out]), Ok(0));
    assert_eq!(p.vm.read_u32(out), Some(GUEST_DEV_PREBOOT));
    assert_eq!(call(&mut p, 33, &[path, 2]), Err(30));
}

#[test]
fn data_is_writable_and_system_stays_read_only() {
    let fixture = Fixture::new();
    fs::create_dir_all(fixture.0.join("Data/Users")).unwrap();
    fs::create_dir_all(fixture.0.join("Data/private/var")).unwrap();
    fs::create_dir_all(fixture.0.join("rootfs/System")).unwrap();
    let lower = fixture.0.join("rootfs/System/readonly");
    fs::write(&lower, b"readonly").unwrap();
    let mut p = fixture.spawn("/").unwrap();
    let path = p.loaded.initial_sp - 2048;
    assert!(p.vm.guest_write_bytes(path, b"/System/readonly\0"));
    assert_eq!(call(&mut p, 33, &[path, 2]), Err(30));
    assert_eq!(call(&mut p, 466, &[0, path, 2, 0]), Err(30));
    assert_eq!(call(&mut p, 33, &[path, 4]), Ok(0));
    let out = path - 4096;
    assert_eq!(call(&mut p, 345, &[path, out]), Ok(0));
    assert_eq!(p.vm.read_u32(out + 48), Some(GUEST_DEV_ROOTFS));
    assert_eq!(p.vm.read_u32(out + 64), Some(0x5001));
    assert_eq!(p.vm.read_cstring(out + 88, 1024).unwrap(), "/");
    assert_eq!(call(&mut p, 345, &[path, 0]), Err(14));
    assert_eq!(call(&mut p, 346, &[999, out]), Err(9));
    assert_eq!(call(&mut p, 5, &[path, 0x401, 0]), Err(30));
    let fd = call(&mut p, 5, &[path, 0, 0]).unwrap();
    let write_check = |p: &mut DarwinProcess, filter: u64, arg: u64| {
        p.vm.guest_write_bytes(out + 128, b"Sandbox\0");
        p.vm.guest_write_bytes(out + 144, b"file-write-data\0");
        p.vm.write_u64(out, out + 80);
        p.vm.write_u64(out + 16, out + 144);
        p.vm.write_u64(out + 24, filter);
        p.vm.write_u64(out + 32, arg);
        p.vm.write_u64(out + 80, u64::MAX);
        assert_eq!(call(p, 381, &[out + 128, 2, out]), Ok(0));
        p.vm.read_u64(out + 80)
    };
    assert_eq!(write_check(&mut p, 0xf0, fd), Some(1));
    assert_eq!(write_check(&mut p, 1, path), Some(1));
    assert_eq!(call(&mut p, 92, &[fd, 4, 2]), Ok(0));
    assert_eq!(call(&mut p, 4, &[fd, path, 1]), Err(9));
    assert_eq!(call(&mut p, 10, &[path]), Err(30));
    assert_eq!(fs::read(lower).unwrap(), b"readonly");
    for value in ["/Users", "/tmp", "/var"] {
        assert!(p.vm.guest_write_bytes(path, format!("{value}/work\0").as_bytes()));
        assert_eq!(call(&mut p, 136, &[path, 0o755]), Ok(0));
        let dir = call(&mut p, 5, &[path, 0x0010_0000, 0]).unwrap();
        assert!(p.vm.guest_write_bytes(path + 256, b"file\0"));
        let file = call(&mut p, 463, &[dir, path + 256, 0x201, 0o644]).unwrap();
        assert_eq!(call(&mut p, 466, &[dir, path + 256, 2, 0]), Ok(0));
        assert_eq!(write_check(&mut p, 0xf0, file), Some(0));
        assert_eq!(write_check(&mut p, 1, path), Some(0));
        assert_eq!(call(&mut p, 346, &[file, out]), Ok(0));
        assert_eq!(p.vm.read_u32(out + 48), Some(GUEST_DEV_DATA));
        assert_eq!(p.vm.read_u32(out + 64), Some(0x1000));
        assert_eq!(
            p.vm.read_cstring(out + 88, 1024).unwrap(),
            "/System/Volumes/Data"
        );
        assert_eq!(call(&mut p, 3, &[file, path, 1]), Err(9));
        assert_eq!(call(&mut p, 6, &[file]), Ok(0));
        assert_eq!(call(&mut p, 472, &[dir, path + 256, 0]), Ok(0));
        assert_eq!(call(&mut p, 137, &[path]), Ok(0));
    }
    for value in [
        "/tmp/..\\..\\outside",
        "/tmp/../etc/probe",
        "/tmp/CON",
        "/tmp/file:stream",
    ] {
        assert!(p.vm.guest_write_bytes(path, format!("{value}\0").as_bytes()));
        assert!(call(&mut p, 5, &[path, 0x201, 0]).is_err());
    }
}
