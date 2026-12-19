#![cfg(all(windows, target_arch = "x86_64"))]

mod support;

use support::{Fixture, trap};
use wsm::{ipc::Client, session::Session};

#[test]
fn audit_session_right_survives_transit_and_releases_without_clock_alias() {
    let fixture = Fixture::new();
    let session = Session::start(env!("CARGO_BIN_EXE_wsm-sessiond")).unwrap();
    let mut p = fixture.spawn("/").unwrap();
    let mut q = fixture.spawn("/").unwrap();
    q.ipc = Client::connect(session.connect().unwrap()).unwrap();
    let receive = q.ipc.allocate(1).unwrap();
    assert_eq!(q.ipc.publish("audit-port", receive), 0);
    let baseline = q.ipc.stats().unwrap();
    let a = p.ctx.sp - 4096;
    let b = q.ctx.sp - 4096;
    p.ipc = Client::connect(session.connect().unwrap()).unwrap();
    assert_eq!(trap(&mut p, 357, &[a, 48]), 0);
    p.vm.write_u32(a, 502);
    p.vm.write_u32(a + 36, 0);
    assert_eq!(trap(&mut p, 358, &[a, 48]), 0);
    let asid = p.vm.read_u32(a + 36).unwrap();
    let port = trap(&mut p, 428, &[]) as u32;
    assert_ne!(port, wsm::runtime::MACH_PORT_CLOCK_CALENDAR);
    assert_eq!(p.ipc.refs(port, 0), Ok(1));
    assert_eq!(trap(&mut p, 432, &[asid.into(), a]), 0);
    assert_eq!(p.vm.read_u32(a), Some(port));
    assert_eq!(p.ipc.refs(port, 0), Ok(2));
    assert_eq!(p.ipc.deallocate(port), 0);
    assert_eq!(trap(&mut p, 432, &[u32::MAX.into(), 0]), 14);
    assert_eq!(p.ipc.refs(port, 0), Ok(1));
    p.vm.write_u64(a, 0x10);
    assert_eq!(trap(&mut p, 351, &[40, a, 8]), 0);
    let dest = p.ipc.lookup("audit-port").unwrap();
    assert!(p.vm.guest_write_bytes(a, &[0; 40]));
    p.vm.write_u32(a, 0x8000_0013);
    p.vm.write_u32(a + 4, 40);
    p.vm.write_u32(a + 8, dest);
    p.vm.write_u32(a + 24, 1);
    p.vm.write_u32(a + 28, port);
    assert!(p.vm.guest_write_bytes(a + 38, &[17])); // MOVE_SEND
    assert_eq!(p.ipc.mach_msg(&mut p.vm, a, 40, 0, 0, 0, 1, 0), 0);
    assert!(p.ipc.refs(port, 0).is_err());
    drop(p);
    let deadline = std::time::Instant::now() + std::time::Duration::from_secs(3);
    while q.ipc.stats().unwrap().tasks != baseline.tasks {
        assert!(std::time::Instant::now() < deadline);
        std::thread::yield_now();
    }
    assert_eq!(q.ipc.stats().unwrap().ports, baseline.ports + 1);
    q.vm.write_u32(b + 36, asid);
    assert_eq!(trap(&mut q, 351, &[32, b, 48]), 0);
    assert_eq!(q.vm.read_u64(b + 40), Some(0x10));
    assert_eq!(trap(&mut q, 429, &[0x503]), 22);
    assert_eq!(trap(&mut q, 429, &[receive.into()]), 22);
    assert_eq!(trap(&mut q, 23, &[501]), 0);
    assert_eq!(trap(&mut q, 432, &[asid.into(), b]), 1);
    assert_eq!(
        q.ipc
            .mach_msg(&mut q.vm, 0, 0, b, 128, receive, 0x102, 1000),
        0
    );
    let received = q.vm.read_u32(b + 28).unwrap();
    assert_eq!(trap(&mut q, 429, &[received.into()]), asid as i32);
    assert_eq!(q.ipc.refs(received, 0), Ok(1));
    assert_eq!(trap(&mut q, 25, &[]), 501);
    assert_eq!(q.ipc.deallocate(received), 0);
    assert_eq!(q.ipc.stats().unwrap().ports, baseline.ports);
    assert_eq!(trap(&mut q, 429, &[received.into()]), 22);
    assert_eq!(trap(&mut q, 357, &[b, 48]), 0);
    assert_eq!(q.vm.read_u32(b), Some(502));
    assert_eq!(q.vm.read_u32(b + 36), Some(asid));
    assert_eq!(q.vm.read_u64(b + 40), Some(0x10));
}

#[test]
fn shared_audit_flags_permissions_and_abi_errors() {
    let fixture = Fixture::new();
    let session = Session::start(env!("CARGO_BIN_EXE_wsm-sessiond")).unwrap();
    let mut p = fixture.spawn("/").unwrap();
    let mut q = fixture.spawn("/").unwrap();
    p.ipc = Client::connect(session.connect().unwrap()).unwrap();
    p.ipc.claim_init().unwrap();
    q.ipc = Client::connect(session.connect().unwrap()).unwrap();
    let a = p.ctx.sp - 4096;
    let b = q.ctx.sp - 4096;
    assert_eq!(trap(&mut p, 357, &[a, 48]), 0);
    let id = p.vm.read_u32(a + 36).unwrap();
    assert_eq!(p.vm.read_u64(a + 40), Some(0));
    p.vm.write_u64(a, 0x2010);
    assert_eq!(trap(&mut p, 351, &[40, a, 8]), 0);
    assert_eq!(trap(&mut q, 351, &[39, b, 8]), 0);
    assert_eq!(q.vm.read_u64(b), Some(0x2010));
    q.vm.write_u32(b + 36, id);
    assert_eq!(trap(&mut q, 351, &[32, b, 48]), 0);
    assert_eq!(q.vm.read_u64(b + 40), Some(0x2010));
    q.vm.write_u32(b, 1);
    assert_eq!(trap(&mut q, 351, &[28, b, 56]), 0);
    assert_eq!(q.vm.read_u32(b + 40), Some(id));
    assert_eq!(q.vm.read_u64(b + 48), Some(0x2010));
    assert_eq!(trap(&mut q, 351, &[39, 0, 8]), 14);
    assert_eq!(trap(&mut q, 351, &[40, b, 4]), 22);
    q.vm.write_u32(b + 36, 0);
    assert_eq!(trap(&mut q, 351, &[32, b, 48]), 22);
    q.vm.write_u64(b, 1);
    assert_eq!(trap(&mut q, 351, &[40, b, 8]), 22);
    assert_eq!(trap(&mut q, 23, &[501]), 0);
    q.vm.write_u64(b, 0x6010);
    assert_eq!(trap(&mut q, 351, &[40, b, 8]), 22);
    q.vm.write_u32(b, 1);
    assert_eq!(trap(&mut q, 351, &[28, b, 56]), 1);
    q.vm.write_u32(b + 36, id);
    assert_eq!(trap(&mut q, 351, &[32, b, 48]), 0);
    assert_eq!(q.vm.read_u64(b + 4), Some(u64::MAX));
    assert_eq!(q.vm.read_u64(b + 40), Some(0x2010));
    assert_eq!(trap(&mut q, 358, &[b, 48]), 1);
    assert_eq!(trap(&mut q, 354, &[b]), 1);
    assert_eq!(trap(&mut p, 351, &[39, a, 8]), 0);
    assert_eq!(p.vm.read_u64(a), Some(0x2010));
}

#[test]
fn audit_session_changes_preserve_queued_sender_identity() {
    let fixture = Fixture::new();
    let session = Session::start(env!("CARGO_BIN_EXE_wsm-sessiond")).unwrap();
    let mut p = fixture.spawn("/").unwrap();
    let mut q = fixture.spawn("/").unwrap();
    p.ipc = Client::connect(session.connect().unwrap()).unwrap();
    q.ipc = Client::connect(session.connect().unwrap()).unwrap();
    let a = p.ctx.sp - 4096;
    let b = q.ctx.sp - 4096;
    assert_eq!(trap(&mut p, 357, &[a, 48]), 0);
    let original = p.vm.read_u32(a + 36).unwrap();
    p.vm.write_u32(a, 501);
    p.vm.write_u32(a + 4, 0x100);
    p.vm.write_u32(a + 36, u32::MAX);
    assert_eq!(trap(&mut p, 358, &[a, 48]), 0);
    let assigned = p.vm.read_u32(a + 36).unwrap();
    assert!(![0, u32::MAX, original].contains(&assigned));
    assert_eq!(trap(&mut p, 353, &[a]), 0);
    assert_eq!(p.vm.read_u32(a), Some(501));
    q.vm.write_u32(b, p.ipc.pid());
    assert_eq!(trap(&mut q, 351, &[28, b, 56]), 0);
    assert_eq!(q.vm.read_u32(b + 4), Some(501));
    assert_eq!(q.vm.read_u32(b + 8), Some(0x100));
    assert_eq!(q.vm.read_u32(b + 40), Some(assigned));
    assert_eq!(trap(&mut q, 357, &[b, 48]), 0);
    assert_eq!(q.vm.read_u32(b + 36), Some(original));

    let recv = q.ipc.allocate(1).unwrap();
    assert_eq!(q.ipc.publish("sender", recv), 0);
    let send = p.ipc.lookup("sender").unwrap();
    let msg = a + 128;
    assert!(p.vm.guest_write_bytes(msg, &[0; 24]));
    p.vm.write_u32(msg, 19);
    p.vm.write_u32(msg + 4, 24);
    p.vm.write_u32(msg + 8, send);
    assert_eq!(p.ipc.mach_msg(&mut p.vm, msg, 24, 0, 0, 0, 1, 0), 0);
    p.vm.write_u32(a + 36, 0);
    assert_eq!(trap(&mut p, 358, &[a, 48]), 0);
    assert_ne!(p.vm.read_u32(a + 36), Some(assigned));
    assert_eq!(
        trap(&mut q, -31, &[b, 0x03000106, 0, 76, recv.into(), 0, 0]),
        0
    );
    assert_eq!(q.vm.read_u32(b + 24 + 20), Some(501));
    assert_eq!(q.vm.read_u32(b + 24 + 44), Some(assigned));
}
