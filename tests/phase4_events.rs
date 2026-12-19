#![cfg(all(windows, target_arch = "x86_64"))]

mod support;

use std::time::{Duration, Instant};
use support::{Fixture, trap};
use wsm::{ipc::Client, runtime::DarwinProcess, session::Session};

const ADD: u32 = 1;
const ONESHOT: u32 = 16;
const CLEAR: u32 = 32;
const TRIGGER: u32 = 0x01000000;
const EXIT: u32 = 0x80000000;

#[test]
fn mach_guard_context_round_trips_through_mig() {
    let fixture = Fixture::new();
    let mut p = fixture.spawn("/").unwrap();
    let msg = p.ctx.sp - 4096;
    let name = p.ipc.allocate(1).unwrap();
    let guard = 0x501137470;
    let args = [0x103, u64::from(name), guard, 0];
    let context = |p: &mut DarwinProcess| {
        p.vm.guest_write_bytes(msg, &[0; 64]);
        p.vm.write_u32(msg + 20, 3228);
        p.vm.write_u32(msg + 32, name);
        assert_eq!(p.dispatch_mig_rpc(msg, 36, msg, 52, 3), 0);
        assert_eq!(p.vm.read_u32(msg + 32), Some(0));
        p.vm.read_u64(msg + 36).unwrap()
    };

    assert_eq!(trap(&mut p, -41, &args), 0);
    assert_eq!(trap(&mut p, -41, &args), 4);
    assert_eq!(trap(&mut p, -42, &[0x103, args[1], guard + 1]), 4);
    assert_eq!(context(&mut p), guard);
    assert_eq!(trap(&mut p, -42, &args), 0);
    assert_eq!(context(&mut p), 0);
    assert_eq!(trap(&mut p, -42, &args), 4);

    assert_eq!(trap(&mut p, -41, &[0x103, args[1], guard, 1]), 0);
    assert_eq!(context(&mut p), 0);
    assert_eq!(trap(&mut p, -42, &args), 0);
}

#[test]
fn backup_returns_service_receiver_and_queued_requests_on_exit() {
    let fixture = Fixture::new();
    let session = Session::start(env!("CARGO_BIN_EXE_wsm-sessiond")).unwrap();
    let mut p = fixture.spawn("/").unwrap();
    p.ipc = Client::connect(session.connect().unwrap()).unwrap();
    let mut worker = Client::connect(session.connect().unwrap()).unwrap();
    let msg = p.ctx.sp - 4096;
    let guard = 0x1020304080808080;
    p.vm.guest_write_bytes(msg, &[0; 64]);
    p.vm.write_u32(msg, 0x21);
    assert_eq!(trap(&mut p, -24, &[0x103, msg, guard, msg + 48]), 0);
    let service = p.vm.read_u32(msg + 48).unwrap();
    let backup = p.ipc.allocate(1).unwrap();
    assert_eq!(p.ipc.insert(service, service, 20), 0);
    let mut args = [0x103, service as u64, 69, 1, backup as u64, 21, msg];
    assert_eq!(trap(&mut p, -77, &args), 18); // sync must be zero
    args[3] = 0;
    assert_eq!(trap(&mut p, -77, &args), 0);
    assert_eq!(p.vm.read_u32(msg), Some(0));
    assert_eq!(trap(&mut p, -77, &args), 5); // duplicate

    let inbox = worker.allocate(1).unwrap();
    assert_eq!(worker.publish("handoff", inbox), 0);
    let dest = p.ipc.lookup("handoff").unwrap();
    p.vm.guest_write_bytes(msg, &[0; 64]);
    p.vm.write_u32(msg, 0x80000013);
    p.vm.write_u32(msg + 8, dest);
    p.vm.write_u32(msg + 24, 1);
    p.vm.write_u32(msg + 28, service);
    p.vm.write_u32(msg + 36, 16 << 16);
    assert_eq!(p.ipc.mach_msg(&mut p.vm, msg, 40, 0, 0, 0, 1, 0), 0);
    assert_eq!(
        worker.mach_msg(&mut p.vm, 0, 0, msg, 64, inbox, 0x102, 0),
        0
    );
    assert_eq!(p.ipc.refs(service, 1), Ok(0));
    // The worker gets an unguarded receive right and sets a local context.
    let received = p.vm.read_u32(msg + 28).unwrap();
    std::mem::swap(&mut p.ipc, &mut worker);
    assert_eq!(
        trap(&mut p, -41, &[0x103, u64::from(received), 0x1234, 0]),
        0
    );
    std::mem::swap(&mut p.ipc, &mut worker);

    p.vm.guest_write_bytes(msg, &[0; 64]);
    p.vm.write_u32(msg, 19);
    p.vm.write_u32(msg + 8, service);
    p.vm.write_u32(msg + 20, 567);
    assert_eq!(p.ipc.mach_msg(&mut p.vm, msg, 24, 0, 0, 0, 1, 0), 0);
    drop(worker);
    assert_eq!(
        p.ipc
            .mach_msg(&mut p.vm, 0, 0, msg, 64, backup, 0x102, 5000),
        0
    );
    assert_eq!(p.vm.read_u32(msg), Some(0x80001200));
    assert_eq!(p.vm.read_u32(msg + 20), Some(69));
    assert_eq!(p.vm.read_u32(msg + 28), Some(service));
    assert_eq!(p.vm.read_u32(msg + 36), Some(16 << 16));
    // launchd checks the service port guard before resuming service.
    for (value, expected) in [(guard, 0), (guard + 1, 4)] {
        p.vm.guest_write_bytes(msg, &[0; 64]);
        p.vm.write_u32(msg + 20, 3242);
        p.vm.write_u32(msg + 32, service);
        p.vm.write_u32(msg + 36, 8);
        p.vm.write_u32(msg + 40, 2);
        p.vm.write_u64(msg + 44, value);
        assert_eq!(p.dispatch_mig_rpc(msg, 52, msg, 44, 3), 0);
        assert_eq!(p.vm.read_u32(msg + 32), Some(expected));
    }
    assert_eq!(
        p.ipc.mach_msg(&mut p.vm, 0, 0, msg, 64, service, 0x102, 0),
        0
    );
    assert_eq!(p.vm.read_u32(msg + 20), Some(567));
    assert_eq!(p.ipc.modify(service, 1, -1), 0);
    assert_eq!(p.ipc.ready_port(backup), Ok(0)); // one-shot
    assert_eq!(p.ipc.refs(service, 4), Ok(1));
}

fn header(p: &mut DarwinProcess, addr: u64, id: u64, filter: i16, flags: u32) {
    assert!(p.vm.write_u64(addr, id));
    assert!(p.vm.write_u32(addr + 8, filter as u16 as u32 | (flags << 16)));
}

#[test]
fn dynamic_workloop_queue_lifecycle() {
    let f = Fixture::new();
    let mut p = f.spawn("/").unwrap();
    let params = p.ctx.sp - 4096;
    let ch = params + 128;
    let out = params + 256;
    let id = 0x5_0023_4321;
    let create = [1, 0, params, 36];
    let destroy = [2, 0, params, 36];
    let poll = [id, 0, 0, out, 1, 0, 0, 0x20401];
    p.vm.guest_write_bytes(params, &[0; 512]);
    p.vm.write_u32(params, 36);
    p.vm.write_u32(params + 4, 1);
    p.vm.write_u64(params + 8, id);
    assert_eq!(trap(&mut p, 530, &create), 22);
    p.vm.write_u32(params + 16, 31);
    assert_eq!(trap(&mut p, 530, &create), 0);
    assert_eq!(trap(&mut p, 530, &create), 17);
    header(&mut p, ch, 17, -10, ADD | CLEAR);
    p.vm.write_u32(ch + 24, TRIGGER);
    assert_eq!(trap(&mut p, 375, &[id, ch, 1, out, 1, 0, 0, 0x20403]), 0);
    assert_eq!(trap(&mut p, 375, &poll), 1);
    assert_eq!(p.vm.read_u64(out), Some(17));
    assert_eq!(trap(&mut p, 375, &poll), 0);
    assert_eq!(trap(&mut p, 530, &destroy), 0);
    assert_eq!(trap(&mut p, 375, &poll), 2);
    assert_eq!(trap(&mut p, 530, &destroy), 2);
}

#[test]
fn workloop_defers_requests_taken_by_a_synchronous_owner() {
    let f = Fixture::new();
    let mut p = f.spawn("/").unwrap();
    let ch = p.ctx.sp - 4096;
    let out = ch + 128;
    let state = ch + 256;
    let id = 0x5_0023_4320;
    let change = [id, ch, 1, 0, 0, 0, 0, 0x403];
    let poll = [id, 0, 0, out, 1, 0, 0, 0x401];
    assert!(p.vm.guest_write_bytes(ch, &[0; 264]));
    header(&mut p, ch, id, -17, ADD | 4);
    p.vm.write_u32(ch + 12, 0x8ff);
    p.vm.write_u32(ch + 24, 0x111);
    p.vm.write_u64(ch + 48, state);
    p.vm.write_u64(ch + 56, 1);
    p.vm.write_u64(ch + 64, 1);
    p.vm.write_u64(state, 1);
    assert_eq!(trap(&mut p, 375, &change), 0);
    p.vm.write_u64(state, 0x60002000000200);
    assert_eq!(trap(&mut p, 375, &poll), 0);
    // NOTE_WL_DISCOVER_OWNER on a sync-wake knote discovers the main thread.
    header(&mut p, ch, 0x1703, -17, ADD | 8);
    p.vm.write_u32(ch + 24, 0x88);
    p.vm.write_u64(ch + 56, 0);
    assert_eq!(trap(&mut p, 375, &change), 0);
    p.vm.write_u64(state, 1);
    assert_eq!(trap(&mut p, 375, &poll), 0);
    // NOTE_WL_END_OWNERSHIP takes effect even with NOTE_WL_IGNORE_ESTALE.
    header(&mut p, ch, 0x1703, -17, 6);
    p.vm.write_u32(ch + 24, 0x128);
    p.vm.write_u64(ch + 56, 1);
    p.vm.write_u64(ch + 64, 0);
    assert_eq!(trap(&mut p, 375, &change), 0);
    assert_eq!(trap(&mut p, 375, &poll), 1);
    assert_eq!(p.vm.read_u64(out), Some(id));
    assert_eq!(trap(&mut p, 375, &poll), 0);
}

#[test]
fn mach_port_vanishes_only_when_the_receive_right_is_lost() {
    let f = Fixture::new();
    let mut p = f.spawn("/").unwrap();
    let session = Session::start(env!("CARGO_BIN_EXE_wsm-sessiond")).unwrap();
    p.ipc = Client::connect(session.connect().unwrap()).unwrap();
    let q = trap(&mut p, 362, &[]) as u64;
    let ch = p.ctx.sp - 4096;
    let out = ch + 256;
    let poll = [q, 0, 0, out, 1, 0, 0, 1];
    assert!(p.vm.guest_write_bytes(ch, &[0; 512]));
    let gone = p.ipc.allocate(1).unwrap();
    let live = p.ipc.allocate(1).unwrap();
    header(&mut p, ch, gone as u64, -8, ADD | 0x380);
    header(&mut p, ch + 72, live as u64, -8, ADD | 0x380);
    assert_eq!(trap(&mut p, 374, &[q, ch, 2, out, 2, 0, 0, 1]), 0);
    assert_eq!(p.ipc.modify(gone, 1, -1), 0);
    assert_eq!(trap(&mut p, 374, &poll), 1);
    assert_eq!(p.vm.read_u64(out), Some(gone as u64));
    assert_ne!(p.vm.read_u32(out + 8).unwrap() >> 16 & 0x200, 0);
    drop(session);
    assert_eq!(trap(&mut p, 374, &poll), 0);
}

#[test]
fn mixed_poll_rechecks_overlapping_mach_receives_and_keeps_disabled_notes_out() {
    let fixture = Fixture::new();
    let session = Session::start(env!("CARGO_BIN_EXE_wsm-sessiond")).unwrap();
    let mut p = fixture.spawn("/").unwrap();
    p.ipc = Client::connect(session.connect().unwrap()).unwrap();
    let q = trap(&mut p, 362, &[]) as u64;
    let ch = p.ctx.sp - 4096;
    let out = ch + 512;
    let msg = ch + 1024;
    let data = ch + 1536;
    let available = ch + 2048;
    assert!(p.vm.guest_write_bytes(ch, &[0; 2056]));
    let disabled = p.ipc.allocate(1).unwrap();
    let recv = p.ipc.allocate(1).unwrap();
    let set = p.ipc.allocate(3).unwrap();
    assert_eq!(p.ipc.member(recv, set, -22), 0);
    let pid = p.ipc.pid();
    header(&mut p, ch, pid.into(), -5, ADD);
    assert!(p.vm.write_u32(ch + 24, EXIT));
    header(&mut p, ch + 72, disabled.into(), -8, ADD | 8);
    // A direct receive and two EV_UDATA_SPECIFIC watches on a set containing
    // that same port must see successive message sizes, then an empty queue.
    for (i, name) in [recv, set, set].into_iter().enumerate() {
        let at = ch + 72 * (i as u64 + 2);
        header(&mut p, at, name.into(), -8, ADD | 0x100);
        assert!(p.vm.write_u64(at + 16, i as u64 + 1));
        assert!(p.vm.write_u32(at + 24, 6)); // MACH_RCV_MSG | MACH_RCV_LARGE
    }
    assert_eq!(trap(&mut p, 374, &[q, ch, 5, out, 5, 0, 0, 1]), 0);
    for (dest, len, id) in [(disabled, 24, 99), (recv, 24, 100), (recv, 40, 101)] {
        assert!(p.vm.write_u32(msg, 20)); // MAKE_SEND
        assert!(p.vm.write_u32(msg + 4, len));
        assert!(p.vm.write_u32(msg + 8, dest));
        assert!(p.vm.write_u32(msg + 20, id));
        assert_eq!(p.ipc.mach_msg(&mut p.vm, msg, len, 0, 0, 0, 1, 0), 0);
    }
    assert!(p.vm.write_u64(available, 256));
    let poll = [q, 0, 0, out, 5, data, available, 1];
    assert_eq!(trap(&mut p, 374, &poll), 2);
    for (at, tag, address, size, id) in [(out, 1, data, 32, 100), (out + 72, 2, data + 32, 48, 101)]
    {
        assert_eq!(p.vm.read_u64(at + 16), Some(tag));
        assert_eq!(p.vm.read_u32(at + 24), Some(0));
        assert_eq!(p.vm.read_u64(at + 40), Some(address));
        assert_eq!(p.vm.read_u64(at + 48), Some(size));
        assert_eq!(p.vm.read_u32(address + 20), Some(id));
    }
    assert_eq!(p.vm.read_u64(available), Some(176));
    assert_eq!(trap(&mut p, 374, &poll), 0);
    assert_eq!(p.ipc.peek_port(set), Ok(None));
    assert_eq!(p.ipc.peek_port(disabled), Ok(Some((disabled, 24))));
}

#[test]
fn legacy_user_receipt_disable_enable_clear_and_errors() {
    let fixture = Fixture::new();
    let mut p = fixture.spawn("/").unwrap();
    let q = trap(&mut p, 362, &[]) as u64;
    let ch = p.ctx.sp - 4096;
    let out = ch + 256;
    let poll = ch + 512;
    assert!(p.vm.guest_write_bytes(ch, &[0; 528]));
    header(&mut p, ch, 77, -10, ADD | CLEAR | 8 | 64);
    p.vm.write_u32(ch + 12, TRIGGER | 5);
    p.vm.write_u64(ch + 24, 0x123456789);
    let call = [q, ch, 1, out, 1, poll];
    assert_eq!(trap(&mut p, 363, &call), 1);
    assert_eq!(p.vm.read_u32(out + 8), Some(0x4000fff6));
    assert_eq!(p.vm.read_u64(out + 16), Some(0));
    assert_eq!(trap(&mut p, 363, &[q, 0, 0, out, 1, poll]), 0);
    header(&mut p, ch, 77, -10, 4);
    p.vm.write_u32(ch + 12, 0x80000002);
    assert_eq!(trap(&mut p, 363, &call), 1);
    assert_eq!(p.vm.read_u32(out + 12), Some(7));
    assert_eq!(p.vm.read_u64(out + 24), Some(0x123456789));
    assert_eq!(trap(&mut p, 363, &call), 0);
    header(&mut p, ch, 77, -10, 2);
    assert_eq!(trap(&mut p, 363, &call), 0);
    assert_eq!(trap(&mut p, 363, &call), 1);
    assert_eq!(p.vm.read_u64(out + 16), Some(2)); // ENOENT
    assert_eq!(trap(&mut p, 363, &[q, 0, 1, out, 1, poll]), 14);
    assert_eq!(trap(&mut p, 363, &[999, 0, 0, out, 1, poll]), 9);
}

#[test]
fn waitable_timer_and_timeout_keep_distinct_deadlines() {
    let fixture = Fixture::new();
    let mut p = fixture.spawn("/").unwrap();
    let q = trap(&mut p, 362, &[]) as u64;
    let ch = p.ctx.sp - 4096;
    let out = ch + 256;
    let timeout = ch + 512;
    p.vm.guest_write_bytes(ch, &[0; 528]);
    p.vm.write_u64(timeout, 1);
    header(&mut p, ch, 111, -7, ADD | ONESHOT);
    p.vm.write_u64(ch + 16, 8);
    p.vm.write_u64(ch + 32, 0x123456789);
    let start = Instant::now();
    assert_eq!(trap(&mut p, 369, &[q, ch, 1, out, 1, 0, timeout]), 1);
    assert!(start.elapsed() >= Duration::from_millis(8));
    assert!(p.vm.read_u64(out + 16).unwrap() >= 1);
    assert_eq!(p.vm.read_u64(out + 32), Some(0x123456789));
    assert_eq!(trap(&mut p, 369, &[q, 0, 0, out, 1, 1, 0]), 0);
    p.vm.write_u64(timeout, 0);
    p.vm.write_u64(timeout + 8, 3_000_000);
    let start = Instant::now();
    assert_eq!(trap(&mut p, 369, &[q, 0, 0, out, 1, 0, timeout]), 0);
    assert!(start.elapsed() >= Duration::from_millis(3));
    p.vm.write_u64(timeout + 8, 1_000_000_000);
    assert_eq!(trap(&mut p, 369, &[q, 0, 0, out, 1, 0, timeout]), 22);
}

#[test]
fn qos_file_read_stdout_write_and_close_reuse() {
    let fixture = Fixture::new();
    let mut p = fixture.spawn("/").unwrap();
    let q = trap(&mut p, 362, &[]) as u64;
    let ch = p.ctx.sp - 4096;
    let out = ch + 256;
    let path = ch + 512;
    p.vm.guest_write_bytes(ch, &[0; 512]);
    p.vm.guest_write_bytes(path, b"/bin/testprog\0");
    let fd = trap(&mut p, 5, &[path, 0, 0]) as u64;
    assert!(fd > q);
    header(&mut p, ch, 1, -2, ADD | ONESHOT);
    header(&mut p, ch + 72, fd, -1, ADD);
    p.vm.write_u32(ch + 72 + 12, 0x2100);
    p.vm.write_u64(ch + 72 + 16, 0xabbacabba);
    assert_eq!(trap(&mut p, 374, &[q, ch, 2, out, 2, 0, 0, 1]), 2);
    assert_eq!(p.vm.read_u64(out), Some(1));
    assert_eq!(p.vm.read_u64(out + 72), Some(fd));
    assert_eq!(p.vm.read_u32(out + 72 + 12), Some(0x2100));
    assert_eq!(p.vm.read_u64(out + 72 + 16), Some(0xabbacabba));
    assert_eq!(p.vm.read_u64(out + 72 + 32), Some(0x3000));
    let duplicate = trap(&mut p, 41, &[q]) as u64;
    assert_eq!(trap(&mut p, 6, &[q]), 0);
    let poll = [duplicate, 0, 0, out, 1, 0, 0, 1];
    assert_eq!(trap(&mut p, 374, &poll), 1);
    assert_eq!(trap(&mut p, 6, &[fd]), 0);
    assert_eq!(trap(&mut p, 5, &[path, 0, 0]), q as i32);
    assert_eq!(trap(&mut p, 5, &[path, 0, 0]), fd as i32);
    assert_eq!(trap(&mut p, 374, &poll), 0);
}

#[test]
fn audit_trailer_survives_sender_exit_and_short_receive() {
    let fixture = Fixture::new();
    let mut p = fixture.spawn("/").unwrap();
    let session = Session::start(env!("CARGO_BIN_EXE_wsm-sessiond")).unwrap();
    let mut peer = Client::connect(session.connect().unwrap()).unwrap();
    peer.claim_init().unwrap();
    p.ipc = Client::connect(session.connect().unwrap()).unwrap();
    let base = p.ctx.sp - 4096;
    let msg = base + 128;
    let context = 0x123456789abcdef0;
    p.vm.guest_write_bytes(base, &[0; 384]);
    let task = wsm::runtime::MACH_PORT_TASK_SELF as u64;
    assert_eq!(trap(&mut p, -24, &[task, base, context, base + 32]), 0);
    let recv = p.vm.read_u32(base + 32).unwrap();
    assert_eq!(p.ipc.publish("audit", recv), 0);
    let send = peer.lookup("audit").unwrap();
    p.vm.write_u32(msg, 19);
    p.vm.write_u32(msg + 4, 24);
    p.vm.write_u32(msg + 8, send);
    for _ in 0..2 {
        assert_eq!(peer.mach_msg(&mut p.vm, msg, 24, 0, 0, 0, 1, 0), 0);
    }
    drop(peer);
    let recv = u64::from(recv);
    // MACH_RCV_LARGE probes report msgh_size alone and never advance seqno.
    assert_eq!(
        trap(&mut p, -31, &[msg, 0x03000106, 0, 75, recv, 0, 0]) as u32,
        0x10004004
    );
    assert_eq!(p.vm.read_u32(msg + 4), Some(24));
    assert_eq!(trap(&mut p, -31, &[msg, 0x03000106, 0, 76, recv, 0, 0]), 0);
    let trailer = msg + 24;
    assert_eq!(p.vm.read_u32(trailer + 4), Some(52));
    assert_eq!(p.vm.read_u32(trailer + 8), Some(0));
    assert_eq!(p.vm.read_u32(trailer + 40), Some(1)); // guest PID of sender
    assert_eq!(trap(&mut p, 357, &[base, 48]), 0);
    let asid = p.vm.read_u32(base + 36).unwrap();
    assert_ne!(asid, 0);
    assert_eq!(p.vm.read_u32(trailer + 44), Some(asid));
    assert_eq!(trap(&mut p, -31, &[msg, 0x04000106, 0, 84, recv, 0, 0]), 0);
    assert_eq!(p.vm.read_u32(trailer + 4), Some(60));
    assert_eq!(p.vm.read_u32(trailer + 8), Some(1));
    assert_eq!(p.vm.read_u64(trailer + 52), Some(context));
    assert_eq!(p.ipc.status(recv as u32).unwrap()[1], 2);
}

#[test]
fn port_set_peek_qos_inline_receive_and_session_exit() {
    let fixture = Fixture::new();
    let mut p = fixture.spawn("/").unwrap();
    let session = Session::start(env!("CARGO_BIN_EXE_wsm-sessiond")).unwrap();
    p.ipc = Client::connect(session.connect().unwrap()).unwrap();
    let mut peer = Client::connect(session.connect().unwrap()).unwrap();
    let q = trap(&mut p, 362, &[]) as u64;
    let ch = p.ctx.sp - 4096;
    let out = ch + 256;
    let msg = ch + 512;
    let size = ch + 768;
    let timeout = ch + 800;
    p.vm.guest_write_bytes(ch, &[0; 816]);
    let recv = p.ipc.allocate(1).unwrap();
    let set = p.ipc.allocate(3).unwrap();
    assert_eq!(p.ipc.member(recv, set, -22), 0);
    assert_eq!(p.ipc.publish("events", recv), 0);
    let send = peer.lookup("events").unwrap();
    header(&mut p, ch, set as u64, -8, ADD | 0x380);
    let peer_pid = peer.pid() as u64;
    header(&mut p, ch + 72, peer_pid, -5, ADD | 0x180);
    p.vm.write_u32(ch + 72 + 24, EXIT);
    assert_eq!(trap(&mut p, 374, &[q, ch, 2, out, 2, 0, 0, 1]), 0);
    p.vm.write_u32(msg, 19);
    p.vm.write_u32(msg + 4, 24);
    p.vm.write_u32(msg + 8, send);
    p.vm.write_u32(msg + 20, 777);
    assert_eq!(peer.mach_msg(&mut p.vm, msg, 24, 0, 0, 0, 1, 0), 0);
    assert_eq!(trap(&mut p, 374, &[q, 0, 0, out, 1, 0, 0, 1]), 1);
    assert_eq!(p.vm.read_u32(out + 8).unwrap() >> 16 & 0x200, 0);
    assert_eq!(p.vm.read_u64(out + 32), Some(recv as u64));
    assert_eq!(p.ipc.ready_port(set), Ok(recv));
    p.vm.write_u32(ch + 24, 6); // MACH_RCV_MSG | MACH_RCV_LARGE
    p.vm.write_u64(size, 0);
    assert_eq!(trap(&mut p, 374, &[q, ch, 1, out, 1, msg, size, 9]), 1);
    assert_eq!(p.vm.read_u32(out + 24), Some(0x10004004));
    assert_eq!(p.vm.read_u64(out + 48), Some(24));
    assert_eq!(p.ipc.ready_port(set), Ok(recv));
    p.vm.write_u64(msg, 0x88776655);
    p.vm.write_u64(size, 128);
    assert_eq!(trap(&mut p, 374, &[q, ch, 1, out, 1, msg, size, 9]), 1);
    assert_eq!(p.vm.read_u64(msg), Some(0x88776655));
    assert_eq!(p.vm.read_u64(size), Some(96));
    assert_eq!(p.vm.read_u64(out + 40), Some(msg + 96));
    assert_eq!(p.vm.read_u64(out + 48), Some(32));
    assert_eq!(p.vm.read_u32(msg + 96 + 20), Some(777));
    assert_eq!(p.ipc.ready_port(set), Ok(0));
    p.vm.write_u32(ch + 24, 0x03000006); // request the audit trailer
    p.vm.write_u32(msg, 19);
    p.vm.write_u32(msg + 4, 24);
    p.vm.write_u32(msg + 8, send);
    assert_eq!(peer.mach_msg(&mut p.vm, msg, 24, 0, 0, 0, 1, 0), 0);
    p.vm.write_u64(size, 128);
    assert_eq!(trap(&mut p, 374, &[q, ch, 1, out, 1, msg, size, 9]), 1);
    assert_eq!(p.vm.read_u64(size), Some(52));
    assert_eq!(p.vm.read_u64(out + 40), Some(msg + 52));
    assert_eq!(p.vm.read_u64(out + 48), Some(76));
    assert_eq!(p.vm.read_u32(msg + 52 + 24 + 40), Some(peer.pid()));
    drop(peer);
    p.vm.write_u64(timeout, 2);
    assert_eq!(trap(&mut p, 369, &[q, 0, 0, out, 1, 0, timeout]), 1);
    assert_eq!(p.vm.read_u32(out + 12), Some(EXIT));
    // EV_DISPATCH2 keeps the terminal event disabled until acknowledgment.
    header(&mut p, ch + 72, peer_pid, -5, 0x186);
    assert_eq!(trap(&mut p, 374, &[q, ch + 72, 1, 0, 0, 0, 0, 1]), 0);
    assert_eq!(trap(&mut p, 369, &[q, 0, 0, out, 1, 1, 0]), 0);
}

#[test]
fn waiting_thread_yields_until_sibling_triggers_user_event() {
    use wsm::vm::{GUEST_PAGE_SIZE, PROT_EXEC, PROT_READ};
    const SVC: u32 = 0xd4001001;
    let mov = |reg: u32, n: u32| 0xd2800000 | (n << 5) | reg;
    let f = Fixture::new();
    let mut p = f.spawn("/").unwrap();
    let q = trap(&mut p, 362, &[]) as u32;
    let ch = p.ctx.sp - 4096;
    let out = ch + 256;
    let timeout = ch + 512;
    p.vm.guest_write_bytes(ch, &[0; 528]);
    header(&mut p, ch, 23, -10, ADD | ONESHOT);
    header(&mut p, ch + 32, 23, -10, 0);
    p.vm.write_u32(ch + 44, TRIGGER);
    p.vm.write_u64(timeout, 1);

    let main =
        p.vm.map_anon(0, GUEST_PAGE_SIZE, PROT_READ | PROT_EXEC, false)
            .unwrap();
    let worker = main + 256;
    let mut install = |pc, words: &[u32]| {
        let bytes = words
            .iter()
            .flat_map(|n| n.to_le_bytes())
            .collect::<Vec<_>>();
        assert!(p.vm.write_bytes_force(pc, &bytes));
    };
    install(
        main,
        &[
            SVC, // bsdthread_create
            mov(0, q),
            0xaa1303e1,
            mov(2, 1),
            0xaa1403e3,
            mov(4, 1),
            0xaa1503e5,
            mov(16, 363),
            SVC, // kevent(q, x19, 1, x20, 1, x21)
            mov(16, 1),
            SVC,
        ],
    );
    install(
        worker,
        &[
            mov(16, 20),
            SVC, // yield so the main thread can register
            mov(0, q),
            0xaa0303e1,
            mov(2, 1),
            mov(3, 0),
            mov(4, 0),
            mov(5, 0),
            mov(16, 363),
            SVC, // kevent(q, argument, 1, 0, 0, 0)
            mov(0, 0),
            mov(1, 0),
            mov(2, 0),
            mov(16, 361),
            SVC,
        ],
    );
    assert!(trap(&mut p, 366, &[worker, worker, 512, 0, 0]) > 0);
    p.ctx.pc = main;
    p.ctx.x[..5].copy_from_slice(&[0, ch + 32, GUEST_PAGE_SIZE, 0, 0]);
    p.ctx.x[16] = 360;
    p.ctx.x[19..22].copy_from_slice(&[ch, out, timeout]);
    assert_eq!(p.run().unwrap(), 1);
    assert_eq!(p.vm.read_u64(out), Some(23));
}

#[test]
fn task_name_identifies_peer_without_granting_task_control() {
    let fixture = Fixture::new();
    let session = Session::start(env!("CARGO_BIN_EXE_wsm-sessiond")).unwrap();
    let mut p = fixture.spawn("/").unwrap();
    p.ipc = Client::connect(session.connect().unwrap()).unwrap();
    let peer = Client::connect(session.connect().unwrap()).unwrap();
    let pid = peer.pid() as u64;
    let addr = p.ctx.sp - 4096;
    assert_eq!(trap(&mut p, -44, &[0x103, pid, addr]), 0);
    let name = p.vm.read_u32(addr).unwrap() as u64;
    assert_ne!(name, 0x103);
    assert_eq!(trap(&mut p, -46, &[name, addr]), 0);
    assert_eq!(p.vm.read_u32(addr), Some(pid as u32));
    assert_ne!(trap(&mut p, -46, &[0x303, addr]), 0);
    assert_ne!(trap(&mut p, -10, &[name, addr, 16384, 1]), 0);
    p.vm.guest_write_bytes(addr, &[0; 40]);
    p.vm.write_u32(addr + 8, name as u32);
    p.vm.write_u32(addr + 20, 3405);
    p.vm.write_u32(addr + 32, 15);
    p.vm.write_u32(addr + 36, 8);
    assert_eq!(p.dispatch_mig_rpc(addr, 40, addr, 256, 3), 0);
    assert_eq!(p.vm.read_u32(addr + 60), Some(pid as u32));
    drop(peer);
    let deadline = Instant::now() + Duration::from_secs(3);
    while p.ipc.process_alive(pid as u32) {
        assert!(Instant::now() < deadline);
    }
    assert_ne!(trap(&mut p, -46, &[name, addr]), 0);
    assert_ne!(trap(&mut p, -44, &[0x103, pid, addr]), 0);
}
