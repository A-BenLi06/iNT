//! Exercise the Darwin /dev/fsevents ABI via BSD traps and a private sessiond.
#![cfg(all(windows, target_arch = "x86_64"))]

mod support;

use std::{fs, process::Command};
use support::{Fixture, trap};
use wsm::vfs::{GUEST_DEV_DATA, GUEST_DEV_DEVFS, S_IFCHR, S_IFMT, S_IFREG};
use wsm::{ipc::Client, runtime::DarwinProcess, session::Session};

const CLONE: u64 = 0x8018_7301;
const DEVICE_FILTER: u64 = 0x800c_7364;
const FIONBIO: u64 = 0x8004_667e;
const DELETE: u32 = 1;
const RENAME: u32 = 3;
const DONE: u16 = 0xb33f;
const EAGAIN: i32 = 35;

fn call(p: &mut DarwinProcess, num: i32, args: &[u64]) -> Result<u64, i32> {
    let result = trap(p, num, args);
    if p.ctx.nzcv & (1 << 29) != 0 {
        Err(result)
    } else {
        Ok(result as u64)
    }
}

fn open(p: &mut DarwinProcess) -> Result<u64, i32> {
    let path = p.loaded.initial_sp - 512;
    assert!(p.vm.guest_write_bytes(path, b"/dev/fsevents\0"));
    call(p, 5, &[path, 0, 0])
}

fn clone_args(p: &mut DarwinProcess, kinds: &[u32]) -> u64 {
    let args = p.loaded.initial_sp - 1024;
    let mut actions = [0; 16];
    for &kind in kinds {
        actions[kind as usize] = 1; // FSE_REPORT
    }
    assert!(p.vm.guest_write_bytes(args + 32, &actions));
    assert!(p.vm.write_u64(args, args + 32));
    assert!(p.vm.write_u32(args + 8, actions.len() as u32));
    assert!(p.vm.write_u32(args + 12, 64));
    assert!(p.vm.write_u64(args + 16, args + 24));
    assert!(p.vm.write_u32(args + 24, u32::MAX));
    args
}

fn subscribe(p: &mut DarwinProcess, dev: u64, kinds: &[u32]) -> u64 {
    let args = clone_args(p, kinds);
    assert_eq!(call(p, 54, &[dev, CLONE, args]), Ok(0));
    let fd = u64::from(p.vm.read_u32(args + 24).unwrap());
    assert!(fd >= 3 && fd != dev && fd != u32::MAX as u64);
    assert_eq!(call(p, 92, &[fd, 4, 4]), Ok(0)); // F_SETFL O_NONBLOCK
    assert_eq!(call(p, 92, &[fd, 3]).unwrap() & 4, 4);
    fd
}

fn read(p: &mut DarwinProcess, fd: u64) -> Result<Vec<u8>, i32> {
    let out = p.loaded.initial_sp - 8192;
    let n = call(p, 3, &[fd, out, 4096])?;
    assert!((1..=4096).contains(&n));
    let mut bytes = vec![0; n as usize];
    assert!(p.vm.read_bytes(out, &mut bytes));
    Ok(bytes)
}

fn edit(p: &mut DarwinProcess) {
    let src = p.loaded.initial_sp - 2048;
    let dst = src + 128;
    assert!(p.vm.guest_write_bytes(src, b"/tmp/from\0"));
    assert!(p.vm.guest_write_bytes(dst, b"/tmp/to\0"));
    let fd = call(p, 5, &[src, 0xa02, 0o600]).unwrap();
    assert_eq!(call(p, 4, &[fd, src, 9]), Ok(9));
    assert_eq!(call(p, 6, &[fd]), Ok(0));
    assert_eq!(call(p, 128, &[src, dst]), Ok(0));
    assert_eq!(call(p, 10, &[dst]), Ok(0));
    // A failed operation must not publish a second delete.
    assert_eq!(call(p, 10, &[dst]), Err(2));
}

// The XNU stream packs records without alignment padding. FSE_ARG_DONE
// occupies two bytes and has no length field.
fn take<const N: usize>(bytes: &mut &[u8]) -> [u8; N] {
    let (data, rest) = bytes.split_at(N);
    *bytes = rest;
    data.try_into().unwrap()
}

fn arg<'a>(bytes: &mut &'a [u8], expected: u16) -> &'a [u8] {
    assert_eq!(u16::from_le_bytes(take(bytes)), expected);
    let len = u16::from_le_bytes(take(bytes)) as usize;
    let (value, rest) = bytes.split_at(len);
    *bytes = rest;
    value
}

fn record(bytes: &mut &[u8], kind: u32, pid: u32) -> (u64, u64) {
    assert_eq!(u32::from_le_bytes(take(bytes)), kind);
    assert_eq!(u32::from_le_bytes(take(bytes)), pid);
    let src = if kind == RENAME {
        "/private/tmp/from\0"
    } else {
        "/private/tmp/to\0"
    };
    assert_eq!(arg(bytes, 2), src.as_bytes());
    assert_eq!(arg(bytes, 9), GUEST_DEV_DATA.to_le_bytes());
    let ino = u64::from_le_bytes(arg(bytes, 7).try_into().unwrap());
    assert_ne!(ino, 0);
    let mode = u32::from_le_bytes(arg(bytes, 10).try_into().unwrap());
    assert_eq!(mode as u16 & S_IFMT, S_IFREG);
    assert_eq!(arg(bytes, 8), 0u32.to_le_bytes());
    assert_eq!(arg(bytes, 11), 0u32.to_le_bytes());
    if kind == RENAME {
        // An absent destination has no previous inode metadata.
        assert_eq!(arg(bytes, 2), b"/private/tmp/to\0");
    }
    let time = u64::from_le_bytes(arg(bytes, 5).try_into().unwrap());
    assert_ne!(time, 0);
    assert_eq!(u16::from_le_bytes(take(bytes)), DONE);
    (ino, time)
}

#[test]
fn device_permissions_and_lp64_clone_errors() {
    let fixture = Fixture::new();
    let mut p = fixture.spawn("/").unwrap();
    assert_eq!(call(&mut p, 25, &[]), Ok(0));
    let dev = open(&mut p).unwrap();
    let out = p.loaded.initial_sp - 8192;
    assert_eq!(call(&mut p, 339, &[dev, out]), Ok(0));
    assert_eq!(p.vm.read_u32(out), Some(GUEST_DEV_DEVFS));
    assert_eq!(p.vm.read_u32(out + 4).unwrap() as u16 & S_IFMT, S_IFCHR);
    let args = clone_args(&mut p, &[RENAME]);
    for count in [0, 4097] {
        assert!(p.vm.write_u32(args + 8, count));
        assert_eq!(call(&mut p, 54, &[dev, CLONE, args]), Err(22));
    }
    for ptr in [0, 16] {
        clone_args(&mut p, &[RENAME]);
        assert!(p.vm.write_u64(args + ptr, 0));
        assert_eq!(call(&mut p, 54, &[dev, CLONE, args]), Err(14));
    }
    let fd = subscribe(&mut p, dev, &[RENAME]);
    assert_eq!(call(&mut p, 6, &[dev]), Ok(0));
    assert_eq!(call(&mut p, 3, &[fd, out, 2047]), Err(22));
    assert_eq!(read(&mut p, fd), Err(EAGAIN));
    assert_eq!(call(&mut p, 6, &[fd]), Ok(0));
    assert_eq!(read(&mut p, fd), Err(9));
    assert_eq!(call(&mut p, 23, &[501]), Ok(0));
    assert_eq!(open(&mut p), Err(1));
}

#[test]
fn another_worker_renames_and_deletes() {
    const WORKER: &str = "WSM_TEST_FSEVENTS_WRITER";
    if let Some(dir) = std::env::var_os(WORKER) {
        let mut writer =
            DarwinProcess::spawn(dir.as_ref(), "/", "/bin/testprog", &[], &[], true, false)
                .unwrap();
        edit(&mut writer);
        fs::write(
            std::path::Path::new(&dir).join("writer.pid"),
            writer.ipc.pid().to_le_bytes(),
        )
        .unwrap();
        return;
    }
    let fixture = Fixture::new();
    let session = Session::start_phase5(env!("CARGO_BIN_EXE_wsm-sessiond")).unwrap();
    let mut p = fixture.spawn("/").unwrap();
    p.ipc = Client::connect(session.connect().unwrap()).unwrap();
    let dev = open(&mut p).unwrap();
    let both = subscribe(&mut p, dev, &[DELETE, RENAME]);
    let deletes = subscribe(&mut p, dev, &[DELETE]);
    assert_eq!(call(&mut p, 6, &[dev]), Ok(0));
    let mut cmd = Command::new(std::env::current_exe().unwrap());
    let status = session
        .configure(&mut cmd)
        .args(["--exact", "another_worker_renames_and_deletes"])
        .env(WORKER, &fixture.0)
        .status()
        .unwrap();
    assert!(status.success());
    let pid = u32::from_le_bytes(
        fs::read(fixture.0.join("writer.pid"))
            .unwrap()
            .try_into()
            .unwrap(),
    );
    assert_ne!(pid, p.ipc.pid());
    let events = read(&mut p, both).unwrap();
    let mut stream = events.as_slice();
    let (from, renamed) = record(&mut stream, RENAME, pid);
    let second;
    if stream.is_empty() {
        second = read(&mut p, both).unwrap();
        stream = &second;
    }
    let (to, deleted) = record(&mut stream, DELETE, pid);
    assert!(stream.is_empty());
    assert_eq!(from, to);
    assert!(renamed <= deleted);
    let filtered = read(&mut p, deletes).unwrap();
    let mut stream = filtered.as_slice();
    assert_eq!(record(&mut stream, DELETE, pid), (to, deleted));
    assert!(stream.is_empty());
    for fd in [both, deletes] {
        assert_eq!(read(&mut p, fd), Err(EAGAIN));
        assert_eq!(call(&mut p, 6, &[fd]), Ok(0));
    }
}

#[test]
fn cloned_stream_survives_dup_and_fionbio_changes() {
    let fixture = Fixture::new();
    let mut p = fixture.spawn("/").unwrap();
    let dev = open(&mut p).unwrap();
    let fd = subscribe(&mut p, dev, &[DELETE]);
    let flag = p.loaded.initial_sp - 512;
    for value in [0, 1] {
        assert!(p.vm.write_u32(flag, value));
        assert_eq!(call(&mut p, 54, &[fd, FIONBIO, flag]), Ok(0));
        assert_eq!(
            call(&mut p, 92, &[fd, 3]).unwrap() & 4,
            u64::from(value) * 4
        );
    }
    let dup = call(&mut p, 41, &[fd]).unwrap();
    assert_ne!(dup, fd);
    assert_eq!(call(&mut p, 6, &[fd]), Ok(0));
    assert_eq!(call(&mut p, 6, &[dev]), Ok(0));
    assert_eq!(read(&mut p, dup), Err(EAGAIN));
    edit(&mut p);
    let bytes = read(&mut p, dup).unwrap();
    let mut stream = bytes.as_slice();
    record(&mut stream, DELETE, p.ipc.pid());
    assert!(stream.is_empty());
    assert_eq!(call(&mut p, 6, &[dup]), Ok(0));
}

#[test]
fn edits_before_subscription_and_after_close_do_not_replay() {
    let fixture = Fixture::new();
    let mut p = fixture.spawn("/").unwrap();
    edit(&mut p);
    let dev = open(&mut p).unwrap();
    for _ in 0..10 {
        let fd = subscribe(&mut p, dev, &[DELETE]);
        assert_eq!(read(&mut p, fd), Err(EAGAIN));
        assert_eq!(call(&mut p, 6, &[fd]), Ok(0));
        edit(&mut p);
    }
    let fd = subscribe(&mut p, dev, &[DELETE]);
    let filter = p.loaded.initial_sp - 1536;
    assert!(p.vm.write_u32(filter, 1));
    assert!(p.vm.write_u64(filter + 4, filter + 16));
    assert!(p.vm.write_u32(filter + 16, GUEST_DEV_DATA));
    assert_eq!(call(&mut p, 54, &[fd, DEVICE_FILTER, filter]), Ok(0));
    edit(&mut p);
    assert_eq!(read(&mut p, fd), Err(EAGAIN));
    // Clear the device exclusion after the producer cached the interest mask.
    assert!(p.vm.write_u32(filter, 0));
    assert_eq!(call(&mut p, 54, &[fd, DEVICE_FILTER, filter]), Ok(0));
    edit(&mut p);
    let bytes = read(&mut p, fd).unwrap();
    let mut stream = bytes.as_slice();
    record(&mut stream, DELETE, p.ipc.pid());
    assert!(stream.is_empty());
    assert_eq!(call(&mut p, 6, &[fd]), Ok(0));
    assert_eq!(call(&mut p, 6, &[dev]), Ok(0));
}
