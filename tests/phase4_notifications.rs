#![cfg(all(windows, target_arch = "x86_64"))]

mod support;

use support::{Fixture, trap};
use wsm::{ipc::Client, runtime::DarwinProcess, session::Session};

const SEND_POSSIBLE: u64 = 66;
const DEAD_NAME: u64 = 72;
const SEND_NOTIFY: u64 = 0x80;

fn receive(p: &mut DarwinProcess, inbox: u32, name: u32, kind: u64) {
    let msg = p.ctx.sp - 4096;
    assert_eq!(
        p.ipc.mach_msg(&mut p.vm, 0, 0, msg, 128, inbox, 0x102, 0),
        0
    );
    assert_eq!(p.vm.read_u32(msg + 4), Some(36));
    assert_eq!(p.vm.read_u32(msg + 20), Some(kind as u32));
    assert_eq!(p.vm.read_u32(msg + 32), Some(name));
    assert_eq!(p.ipc.ready_port(inbox), Ok(0));
}

#[test]
fn delayed_send_possible_arms_on_timeout_and_fires_once_for_senders_name() {
    let fixture = Fixture::new();
    let session = Session::start(env!("CARGO_BIN_EXE_wsm-sessiond")).unwrap();
    let mut p = fixture.spawn("/").unwrap();
    p.ipc = Client::connect(session.connect().unwrap()).unwrap();
    let mut service = Client::connect(session.connect().unwrap()).unwrap();
    let port = service.allocate(1).unwrap();
    assert_eq!(service.publish("service", port), 0);
    assert_eq!(service.set_qlimit(port, 1), 0);
    let inbox = p.ipc.allocate(1).unwrap();
    let dest = p.ipc.lookup("service").unwrap();
    assert_ne!(dest, port);
    let msg = p.ctx.sp - 4096;
    let args = [0x103, dest as u64, SEND_POSSIBLE, 0, inbox as u64, 21, msg];
    assert_eq!(trap(&mut p, -77, &args), 0);
    assert_eq!(p.vm.read_u32(msg), Some(0));
    assert_eq!(p.ipc.ready_port(inbox), Ok(0));

    // A normal send timeout does not arm the request.
    for (extra, expect_notice) in [(0, false), (SEND_NOTIFY, true), (SEND_NOTIFY, false)] {
        assert!(p.vm.guest_write_bytes(msg, &[0; 24]));
        p.vm.write_u32(msg, 19);
        p.vm.write_u32(msg + 8, dest);
        assert_eq!(p.ipc.mach_msg(&mut p.vm, msg, 24, 0, 0, 0, 0x11, 0), 0);
        assert_eq!(
            p.ipc.mach_msg(&mut p.vm, msg, 24, 0, 0, 0, 0x11 | extra, 0),
            0x10000004
        );
        assert_eq!(p.ipc.ready_port(inbox), Ok(0));
        assert_eq!(
            service.mach_msg(&mut p.vm, 0, 0, msg, 128, port, 0x102, 0),
            0
        );
        if expect_notice {
            receive(&mut p, inbox, dest, SEND_POSSIBLE);
        } else {
            assert_eq!(p.ipc.ready_port(inbox), Ok(0));
        }
    }
    assert_eq!(p.ipc.status(inbox).unwrap()[1], 1);
}

#[test]
fn send_possible_handles_immediate_delivery_replacement_and_death() {
    let fixture = Fixture::new();
    let mut p = fixture.spawn("/").unwrap();
    let port = p.ipc.allocate(1).unwrap();
    assert_eq!(p.ipc.insert(port, port, 20), 0);
    let inbox = p.ipc.allocate(1).unwrap();
    let out = p.ctx.sp - 2048;
    let mut args = [0x103, port as u64, SEND_POSSIBLE, 1, inbox as u64, 21, out];
    assert_eq!(trap(&mut p, -77, &args), 0);
    receive(&mut p, inbox, port, SEND_POSSIBLE);

    assert_eq!(p.ipc.set_qlimit(port, 0), 0);
    assert_eq!(trap(&mut p, -77, &args), 0);
    assert_eq!(p.ipc.ready_port(inbox), Ok(0));
    assert_eq!(p.ipc.set_qlimit(port, 1), 0);
    receive(&mut p, inbox, port, SEND_POSSIBLE);

    // A delayed request replaces a pending dead-name request, returning
    // its previous send-once right, and still reports destination death.
    assert_eq!(p.ipc.request_dead_name(port, inbox, 21), Ok(0));
    args[3] = 0;
    assert_eq!(trap(&mut p, -77, &args), 0);
    let previous = p.vm.read_u32(out).unwrap();
    assert_eq!(p.ipc.refs(previous, 2), Ok(1));
    assert_eq!(p.ipc.deallocate(previous), 0);
    // Disposing of a returned send-once right also notifies the receiver.
    assert_eq!(
        p.ipc.mach_msg(&mut p.vm, 0, 0, out, 128, inbox, 0x102, 0),
        0
    );
    assert_eq!(p.vm.read_u32(out + 4), Some(24));
    assert_eq!(p.vm.read_u32(out + 20), Some(71));
    assert_eq!(p.ipc.modify(port, 1, -1), 0);
    receive(&mut p, inbox, port, DEAD_NAME);
}

#[test]
fn server_exit_wakes_a_pending_rpc_even_before_delivery() {
    let fixture = Fixture::new();
    let session = Session::start(env!("CARGO_BIN_EXE_wsm-sessiond")).unwrap();
    let mut p = fixture.spawn("/").unwrap();
    p.ipc = Client::connect(session.connect().unwrap()).unwrap();
    let reply = p.ipc.allocate(1).unwrap();
    let msg = p.ctx.sp - 4096;
    for (label, delivered) in [("queued", false), ("delivered", true)] {
        let mut server = Client::connect(session.connect().unwrap()).unwrap();
        let port = server.allocate(1).unwrap();
        assert_eq!(server.publish(label, port), 0);
        let dest = p.ipc.lookup(label).unwrap();
        for (i, n) in [0x1513, 24, dest, reply, 0, 0x40000000]
            .into_iter()
            .enumerate()
        {
            assert!(p.vm.write_u32(msg + i as u64 * 4, n));
        }
        assert_eq!(p.ipc.mach_msg(&mut p.vm, msg, 24, 0, 0, 0, 1, 0), 0);
        if delivered {
            assert_eq!(
                server.mach_msg(&mut p.vm, 0, 0, msg, 128, port, 0x102, 0),
                0
            );
        }
        drop(server);
        assert_eq!(
            p.ipc
                .mach_msg(&mut p.vm, 0, 0, msg, 128, reply, 0x102, 2000),
            0
        );
        assert_eq!(p.vm.read_u32(msg), Some(18 << 8));
        assert_eq!(p.vm.read_u32(msg + 4), Some(24));
        assert_eq!(p.vm.read_u32(msg + 12), Some(reply));
        assert_eq!(p.vm.read_u32(msg + 20), Some(71));
        assert_eq!(p.ipc.ready_port(reply), Ok(0));
    }
}
