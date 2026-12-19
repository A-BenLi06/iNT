#![cfg(all(windows, target_arch = "x86_64"))]
mod support;

use support::{Fixture, trap};
use wsm::{ipc::Client, session::Session};

#[test]
fn kernel_timer_wakes_port_set_and_cancels_by_deadline() {
    let fixture = Fixture::new();
    let session = Session::start(env!("CARGO_BIN_EXE_wsm-sessiond")).unwrap();
    let mut p = fixture.spawn("/").unwrap();
    p.ipc = Client::connect(session.connect().unwrap()).unwrap();
    let addr = p.ctx.sp - 4096;
    let baseline = p.ipc.stats().unwrap();
    let timer = trap(&mut p, -91, &[]) as u64;
    assert_ne!(timer, 0);
    assert_eq!(p.ipc.refs(timer as u32, 1), Ok(1));
    let set = p.ipc.allocate(3).unwrap();
    assert_eq!(p.ipc.member(timer as u32, set, -22), 0);

    // A long arm can be cancelled and reports the original absolute deadline.
    let deadline = p.clock.now_ticks_24mhz() + 240_000_000;
    assert_eq!(trap(&mut p, -93, &[timer, deadline]), 0);
    assert_eq!(trap(&mut p, -94, &[timer, addr]), 0);
    assert_eq!(p.vm.read_u64(addr), Some(deadline));
    assert_eq!(trap(&mut p, -94, &[timer, addr]), 0);
    assert_eq!(p.vm.read_u64(addr), Some(0));
    assert_eq!(p.ipc.ready_port(set), Ok(0));

    let deadline = p.clock.now_ticks_24mhz() + 480_000;
    assert_eq!(trap(&mut p, -95, &[timer, 1, deadline, 0]), 0);
    assert_eq!(
        p.ipc
            .mach_msg(&mut p.vm, 0, 0, addr, 128, set, 0x0300_0102, 1500),
        0
    );
    assert!(p.clock.now_ticks_24mhz() >= deadline);
    assert_eq!(p.vm.read_u32(addr), Some(17 << 8));
    assert_eq!(p.vm.read_u32(addr + 4), Some(48));
    assert_eq!(p.vm.read_u32(addr + 12), Some(timer as u32));
    assert_eq!(p.vm.read_u32(addr + 20), Some(0));
    assert_eq!(p.vm.read_u32(addr + 52), Some(52));
    assert_eq!(p.vm.read_u32(addr + 88), Some(0)); // kernel sender
    assert_eq!(p.ipc.ready_port(set), Ok(0));

    // Immediate rearming while the expiration is still queued must coalesce.
    for _ in 0..2 {
        assert_eq!(trap(&mut p, -93, &[timer, 0]), 0);
    }
    assert_eq!(p.ipc.status(timer as u32).unwrap()[4], 1);
    assert_eq!(trap(&mut p, -92, &[timer]), 0);
    assert_ne!(trap(&mut p, -93, &[timer, 0]), 0);
    assert_eq!(p.ipc.destroy(set), 0);
    assert_eq!(p.ipc.stats().unwrap(), baseline);
}

#[test]
fn timer_traps_reject_ordinary_receive_rights() {
    let fixture = Fixture::new();
    let mut p = fixture.spawn("/").unwrap();
    let port = p.ipc.allocate(1).unwrap() as u64;
    for op in [-92, -93, -94, -95] {
        assert_eq!(trap(&mut p, op, &[port, 0, 0, 0]), 4);
    }
    assert_eq!(p.ipc.refs(port as u32, 1), Ok(1));
}
