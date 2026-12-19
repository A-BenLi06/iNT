//! Exercise sessiond, Mach rights in transit and Win32 sections in a second process.
#![cfg(all(windows, target_arch = "x86_64"))]

use std::process::Command;
use wsm::{
    ipc::Client,
    session::Session,
    shared::SharedMapping,
    surface::{B3A8, Plane, SurfaceDesc},
    vm::{GUEST_PAGE_SIZE, VmSpace},
};

const BUF: u64 = 0x2_0010_0000;

fn vm() -> VmSpace {
    let mut vm = VmSpace::new();
    vm.map_anon_fixed(BUF, GUEST_PAGE_SIZE, 3, 3).unwrap();
    vm
}

fn bgra() -> SurfaceDesc {
    let mut desc = SurfaceDesc::bgra(2, 2);
    desc.planes[0].stride = 16;
    desc
}

fn producer() {
    let mut c = Client::from_env().unwrap();
    let mut vm = vm();
    let dest = c.lookup("display").unwrap();
    let s = c.create_surface(bgra()).unwrap();
    let addr = vm.import_shared(s.mapping).unwrap();
    c.lock_surface(s.id, 0).unwrap();
    assert!(vm.write_u32(addr, 0xff00_00ff));
    assert!(vm.write_u32(addr + 16, 0xffff_0000));
    c.unlock_surface(s.id).unwrap();
    // Transfer the only send right and exit before delivery. The queued
    // descriptor must hold the section even after releasing the ID.
    let port = c.surface_port(s.id).unwrap();
    let words = [0x8000_0013, 40, dest, 0, 0, s.id, 1, port, 0, 17 << 16];
    for (i, v) in words.into_iter().enumerate() {
        assert!(vm.write_u32(BUF + 4 * i as u64, v));
    }
    assert_eq!(c.mach_msg(&mut vm, BUF, 40, 0, 0, 0, 0x11, 0), 0);
    c.release_surface(s.id).unwrap();
    assert!(c.lock_surface(s.id, 0).is_err());
}

#[test]
fn transfer_and_swap() {
    if std::env::var_os("WSM_SURFACE_PEER").is_some() {
        return producer();
    }
    let session = Session::start(env!("CARGO_BIN_EXE_wsm-sessiond")).unwrap();
    let connect = || Client::connect(session.connect().unwrap()).unwrap();
    let mut c = connect();
    let mut display = connect();
    let inbox = c.allocate(1).unwrap();
    assert_eq!(c.publish("display", inbox), 0);
    let mut cmd = Command::new(std::env::current_exe().unwrap());
    cmd.args(["--exact", "transfer_and_swap"])
        .env("WSM_SURFACE_PEER", "1");
    assert!(session.configure(&mut cmd).status().unwrap().success());
    let mut vm = vm();
    assert_eq!(c.mach_msg(&mut vm, 0, 0, BUF, 128, inbox, 0x102, 1000), 0);
    let id = vm.read_u32(BUF + 20).unwrap();
    let port = vm.read_u32(BUF + 28).unwrap();
    let s = c.lookup_surface_port(port).unwrap();
    let name = s.mapping.name().to_owned();
    assert_eq!(s.id, id);
    assert_eq!(s.desc, bgra());
    assert_eq!(c.deallocate(port), 0);
    assert!(c.lookup_surface_port(port).is_err());
    let addr = vm.import_shared(s.mapping).unwrap();
    assert_eq!(vm.read_u32(addr), Some(0xff00_00ff));
    let pid = c.pid();
    assert_eq!(c.swap_surface(id), Ok(1));
    let frame = display.acquire_frame(1000).unwrap().unwrap();
    assert_eq!((frame.serial, frame.producer_pid, frame.id), (1, pid, id));
    assert_eq!(frame.desc, bgra());
    assert_eq!(c.lock_surface(id, 5), Err(49));
    assert!(c.swap_surface(id).is_err());
    // Even a stale writable mapping cannot change the committed image.
    assert!(vm.write_u32(addr, 0x1122_3344));
    let mut pixels = vec![0; frame.len()];
    assert!(frame.copy_pixels(&mut pixels[..4]).is_err());
    frame.copy_pixels(&mut pixels).unwrap();
    assert_eq!(&pixels[..4], &[255, 0, 0, 255]);
    assert_eq!(&pixels[16..20], &[0, 0, 255, 255]);
    drop(frame);
    c.lock_surface(id, 0).unwrap();
    assert_eq!(c.swap_surface(id), Ok(2));
    c.release_surface(id).unwrap();
    drop(vm);
    let frame = display.acquire_frame(0).unwrap().unwrap();
    assert_eq!(frame.serial, 2);
    frame.copy_pixels(&mut pixels).unwrap();
    assert_eq!(&pixels[..4], &[68, 51, 34, 17]);
    drop(frame);
    assert!(c.lookup_surface(id).is_err());
    assert_eq!(c.stats().unwrap().mappings, 0);
    assert!(SharedMapping::open(&name, 32).is_err());
}

#[test]
fn plane_bounds_and_allocation_padding() {
    let mut c = Client::default();
    for desc in [
        SurfaceDesc::bgra(0, 1),
        SurfaceDesc::bgra(u32::MAX, 2),
        SurfaceDesc::bgra(8192, 8193),
    ] {
        assert!(c.create_surface(desc).is_err());
    }
    let mut desc = bgra();
    desc.format = B3A8;
    desc.planes.push(Plane {
        width: 2,
        height: 2,
        stride: 2,
        offset: 31,
        bytes_per_element: 1,
    });
    assert!(c.create_surface(desc.clone()).is_err());
    desc.planes[1].offset = 32;
    let s = c.create_surface(desc.clone()).unwrap();
    assert_eq!(s.mapping.len(), 36);
    c.swap_surface(s.id).unwrap();
    c.release_surface(s.id).unwrap();
    let frame = c.acquire_frame(0).unwrap().unwrap();
    assert_eq!(frame.desc, desc);
    drop(frame);
    assert_eq!(c.stats().unwrap().mappings, 0);
    let mut desc = bgra();
    for requested in [0, 31, u32::MAX] {
        desc.alloc_size = Some(requested);
        assert!(c.create_surface(desc.clone()).is_err());
    }
    desc.alloc_size = Some(65536);
    let s = c.create_surface(desc).unwrap();
    assert_eq!(s.mapping.len(), 65536);
    assert_eq!(c.lookup_surface(s.id).unwrap().mapping.len(), 65536);
    c.swap_surface(s.id).unwrap();
    assert_eq!(c.acquire_frame(0).unwrap().unwrap().len(), 65536);
}

#[test]
fn disconnect_releases_locks_and_preserves_queued_frames() {
    let session = Session::start(env!("CARGO_BIN_EXE_wsm-sessiond")).unwrap();
    let connect = || Client::connect(session.connect().unwrap()).unwrap();
    let mut writer = connect();
    let mut reader = connect();
    let mut next = connect();
    assert!(reader.acquire_frame(5).unwrap().is_none());
    let id = writer.create_surface(bgra()).unwrap().id;
    next.lookup_surface(id).unwrap();
    next.lookup_surface(id).unwrap();
    next.release_surface(id).unwrap();
    writer.lock_surface(id, 0).unwrap();
    assert_eq!(next.lock_surface(id, 0), Err(49));
    assert!(next.unlock_surface(id).is_err());
    drop(writer);
    next.lock_surface(id, 1000).unwrap();
    next.swap_surface(id).unwrap();
    let frame = reader.acquire_frame(1000).unwrap().unwrap();
    std::mem::forget(frame); // disconnect with the frame still acquired
    drop(reader);
    next.lock_surface(id, 1000).unwrap();
    next.swap_surface(id).unwrap();
    drop(next);
    let mut consumer = connect();
    let frame = consumer.acquire_frame(0).unwrap().unwrap();
    assert_eq!(frame.serial, 2);
    drop(frame);
    assert!(consumer.acquire_frame(5).unwrap().is_none());
    assert_eq!(consumer.stats().unwrap().mappings, 0);
}
