#![cfg(all(windows, target_arch = "x86_64"))]

mod support;

use std::time::{Duration, Instant};
use support::{Fixture, trap};
use wsm::ipc::Client;
use wsm::runtime::{DarwinProcess, MACH_PORT_TASK_SELF};
use wsm::session::Session;

const CREATE: u32 = 3457;
const RESOLVE: u32 = 3458;
const TASK_INFO: u32 = 3405;
const AUDIT_TOKEN: u32 = 15;
const CONTROL: u32 = 0;
const NAME: u32 = 3;

#[test]
fn deny_attach_protects_only_the_calling_guest_task() {
    let fixture = Fixture::new();
    let session = Session::start(env!("CARGO_BIN_EXE_wsm-sessiond")).unwrap();
    let mut target = fixture.spawn("/").unwrap();
    let mut other = fixture.spawn("/").unwrap();
    target.ipc = Client::connect(session.connect().unwrap()).unwrap();
    target.ipc.claim_init().unwrap();
    other.ipc = Client::connect(session.connect().unwrap()).unwrap();
    let other_pid = u64::from(other.ipc.pid());
    assert_eq!(trap(&mut other, 26, &[10, 1]), 45);
    assert_eq!(trap(&mut target, 26, &[31, other_pid]), 0);
    assert_eq!(trap(&mut target, 26, &[31, 1]), 0);
    for request in [10, 14] {
        assert_eq!(trap(&mut other, 26, &[request, 1]), 1);
        assert_eq!(trap(&mut target, 26, &[request, other_pid]), 45);
        assert_eq!(trap(&mut other, 26, &[request, u32::MAX.into()]), 3);
    }
}

fn write_words(p: &mut DarwinProcess, words: &[u32]) -> u64 {
    let msg = p.loaded.initial_sp - 1024;
    let bytes: Vec<_> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
    assert!(p.vm.guest_write_bytes(msg, &bytes));
    msg
}

fn rpc(p: &mut DarwinProcess, port: u32, id: u32, flavor: u32, count: u32) -> u64 {
    let size = match id {
        CREATE => 24,
        RESOLVE => 36,
        TASK_INFO => 40,
        _ => unreachable!(),
    };
    let msg = write_words(p, &[0x1513, size, port, 0x9003, 0, id, 0, 1, flavor, count]);
    assert_eq!(
        trap(p, -31, &[msg, 0x103, size.into(), 128, 0x9003, 100, 0]),
        0
    );
    assert_eq!(p.vm.read_u32(msg + 20), Some(id + 100));
    msg
}

fn port_rpc(p: &mut DarwinProcess, port: u32, id: u32, flavor: u32) -> Result<u32, u32> {
    let msg = rpc(p, port, id, flavor, 0);
    if p.vm.read_u32(msg + 4) == Some(36) {
        assert_eq!(p.vm.read_u32(msg), Some(0x1200));
        return Err(p.vm.read_u32(msg + 32).unwrap());
    }
    assert_eq!(p.vm.read_u32(msg), Some(0x8000_1200));
    assert_eq!(p.vm.read_u32(msg + 4), Some(40));
    assert_eq!(p.vm.read_u32(msg + 24), Some(1));
    assert_eq!(p.vm.read_u32(msg + 36), Some(17 << 16));
    let port = p.vm.read_u32(msg + 28).unwrap();
    assert_ne!(port, 0);
    Ok(port)
}

fn audit(p: &mut DarwinProcess, port: u32) -> [u32; 8] {
    let msg = rpc(p, port, TASK_INFO, AUDIT_TOKEN, 8);
    assert_eq!(p.vm.read_u32(msg + 4), Some(72));
    assert_eq!(p.vm.read_u32(msg + 32), Some(0));
    assert_eq!(p.vm.read_u32(msg + 36), Some(8));
    std::array::from_fn(|i| p.vm.read_u32(msg + 40 + 4 * i as u64).unwrap())
}

fn assert_map_denied(p: &mut DarwinProcess, name: u32, token: u32) {
    // Use a valid, page-sized memory entry so that only the destination
    // right distinguishes these requests from a supported remote map.
    let mut create = [0u32; 17];
    create[..7].copy_from_slice(&[0x8000_1513, 68, MACH_PORT_TASK_SELF, 0x9003, 0, 4817, 1]);
    create[9] = 19 << 16;
    create[11] = 1;
    create[12] = wsm::vm::GUEST_PAGE_SIZE as u32;
    create[16] = 0x60003; // named purgeable memory, read/write
    let msg = write_words(p, &create);
    assert_eq!(trap(p, -31, &[msg, 0x103, 68, 128, 0x9003, 100, 0]), 0);
    assert_eq!(p.vm.read_u32(msg + 4), Some(56));
    let entry = p.vm.read_u32(msg + 28).unwrap();

    let mut map = [0u32; 25];
    map[..8].copy_from_slice(&[0x8000_1513, 100, name, 0x9003, 0, 4811, 1, entry]);
    map[9] = 19 << 16;
    map[11] = 1;
    map[14] = wsm::vm::GUEST_PAGE_SIZE as u32;
    map[18] = 1; // VM_FLAGS_ANYWHERE
    map[22..].copy_from_slice(&[1, 1, 2]); // read-only, VM_INHERIT_NONE
    write_words(p, &map);
    assert_eq!(trap(p, -31, &[msg, 0x103, 100, 128, 0x9003, 100, 0]), 0);
    assert_eq!(p.vm.read_u32(msg + 20), Some(4911));
    assert_eq!(p.vm.read_u32(msg + 32), Some(17)); // KERN_INVALID_RIGHT

    // The identity token is not a VM endpoint, even on direct dispatch.
    map[2] = token;
    write_words(p, &map);
    assert_eq!(p.dispatch_mig_rpc(msg, 100, msg, 128, 3), 0);
    assert_eq!(p.vm.read_u32(msg + 32), Some((-303i32) as u32));
    assert_eq!(p.ipc.refs(entry, 0), Ok(1));
    assert_eq!(p.ipc.deallocate(entry), 0);
}

#[test]
fn token_and_task_names_have_distinct_rights() {
    let fixture = Fixture::new();
    let mut p = fixture.spawn("/").unwrap();
    let token = port_rpc(&mut p, MACH_PORT_TASK_SELF, CREATE, 0).unwrap();
    assert_ne!(token, MACH_PORT_TASK_SELF);
    let name = port_rpc(&mut p, token, RESOLVE, NAME).unwrap();
    assert_ne!(name, token);
    assert_ne!(name, MACH_PORT_TASK_SELF);
    let out = p.loaded.initial_sp - 256;
    assert_eq!(trap(&mut p, -46, &[token.into(), out]), 4);
    assert_eq!(trap(&mut p, -46, &[name.into(), out]), 0);
    assert_eq!(p.vm.read_u32(out), Some(p.ipc.pid()));
    assert_eq!(trap(&mut p, -10, &[name.into(), out, 16384, 1]), 4);
    assert_eq!(
        port_rpc(&mut p, token, RESOLVE, CONTROL),
        Ok(MACH_PORT_TASK_SELF)
    );
    assert_eq!(p.ipc.refs(MACH_PORT_TASK_SELF, 0), Ok(2));
    assert_eq!(p.ipc.deallocate(MACH_PORT_TASK_SELF), 0);
    assert_eq!(p.ipc.refs(token, 0), Ok(1));
    assert_eq!(port_rpc(&mut p, token, RESOLVE, 4), Err(4));
    assert_eq!(
        port_rpc(&mut p, MACH_PORT_TASK_SELF, RESOLVE, NAME),
        Err((-303i32) as u32)
    );
    let msg = write_words(&mut p, &[0x1513, 32, token, 0x9003, 0, RESOLVE, 0, 1]);
    assert_eq!(
        trap(&mut p, -31, &[msg, 0x103, 32, 128, 0x9003, 100, 0]),
        0x1000_0008
    );
    assert_eq!(p.ipc.deallocate(token), 0);
    assert_eq!(audit(&mut p, name), audit(&mut p, MACH_PORT_TASK_SELF));
    assert_eq!(p.ipc.deallocate(name), 0);
}

#[test]
fn transferred_token_identifies_a_live_task_without_granting_control() {
    let fixture = Fixture::new();
    let session = Session::start(env!("CARGO_BIN_EXE_wsm-sessiond")).unwrap();
    let mut p = fixture.spawn("/").unwrap();
    let mut q = fixture.spawn("/").unwrap();
    p.ipc = Client::connect(session.connect().unwrap()).unwrap();
    p.ipc.claim_init().unwrap();
    q.ipc = Client::connect(session.connect().unwrap()).unwrap();
    let receive = q.ipc.allocate(1).unwrap();
    assert_eq!(q.ipc.publish("identity", receive), 0);
    let dest = p.ipc.lookup("identity").unwrap();
    let token = port_rpc(&mut p, MACH_PORT_TASK_SELF, CREATE, 0).unwrap();
    let msg = write_words(
        &mut p,
        &[0x8000_0013, 40, dest, 0, 0, 10054, 1, token, 0, 17 << 16],
    );
    assert_eq!(p.ipc.mach_msg(&mut p.vm, msg, 40, 0, 0, 0, 1, 0), 0);
    assert!(p.ipc.refs(token, 0).is_err());
    let buf = q.loaded.initial_sp - 256;
    assert_eq!(
        q.ipc
            .mach_msg(&mut q.vm, 0, 0, buf, 128, receive, 0x102, 1000),
        0
    );
    let received = q.vm.read_u32(buf + 28).unwrap();
    assert_eq!(q.ipc.refs(received, 0), Ok(1));
    // This unsigned fixture is root but has no task port entitlement.
    assert_eq!(trap(&mut q, 25, &[]), 0);
    for flavor in [CONTROL, 1, 2] {
        assert_eq!(port_rpc(&mut q, received, RESOLVE, flavor), Err(8));
    }
    let name = port_rpc(&mut q, received, RESOLVE, NAME).unwrap();
    assert_eq!(trap(&mut q, -46, &[name.into(), buf]), 0);
    assert_eq!(q.vm.read_u32(buf), Some(1));
    let too_short = rpc(&mut q, name, TASK_INFO, AUDIT_TOKEN, 7);
    assert_eq!(q.vm.read_u32(too_short + 32), Some(4));
    let dyld = rpc(&mut q, name, TASK_INFO, 17, 5);
    assert_eq!(q.vm.read_u32(dyld + 32), Some((-303i32) as u32));
    assert_map_denied(&mut q, name, received);

    // TASK_AUDIT_TOKEN reflects credentials at query time, including the
    // target's audit session and separate real/effective uid and gid.
    let before = audit(&mut q, name);
    let info = p.loaded.initial_sp - 256;
    assert_eq!(trap(&mut p, 357, &[info, 48]), 0);
    assert!(p.vm.write_u32(info, 502));
    assert!(p.vm.write_u32(info + 36, u32::MAX));
    assert_eq!(trap(&mut p, 358, &[info, 48]), 0);
    let asid = p.vm.read_u32(info + 36).unwrap();
    assert_ne!(asid, before[6]);
    assert_eq!(trap(&mut p, 181, &[20]), 0);
    assert_eq!(trap(&mut p, 182, &[90]), 0);
    assert_eq!(trap(&mut p, 183, &[501]), 0);
    assert_eq!(audit(&mut q, name), [502, 501, 90, 0, 20, 1, asid, 1]);
    assert_eq!(audit(&mut q, name), audit(&mut p, MACH_PORT_TASK_SELF));
    assert_eq!(q.ipc.refs(received, 0), Ok(1));

    drop(p);
    let deadline = Instant::now() + Duration::from_secs(3);
    while q.ipc.process_alive(1) {
        assert!(Instant::now() < deadline);
        std::thread::yield_now();
    }
    for dead in [received, name] {
        assert_eq!(q.ipc.refs(dead, 4), Ok(1)); // MACH_PORT_RIGHT_DEAD_NAME
        assert_eq!(trap(&mut q, -46, &[dead.into(), buf]), 4);
        assert_eq!(q.ipc.deallocate(dead), 0);
    }
}
