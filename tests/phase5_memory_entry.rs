//! Mach shared entries back XPC's zero-copy print reply buffer.
#![cfg(all(windows, target_arch = "x86_64"))]

mod support;

use support::{Fixture, trap};
use wsm::ipc::Client;
use wsm::runtime::{DarwinProcess, MACH_PORT_TASK_SELF};
use wsm::session::Session;
use wsm::vm::{GUEST_PAGE_SIZE as PAGE, PROT_READ, PROT_WRITE};

#[test]
fn xpc_connection_checks_service_and_delivers_no_senders_once() {
    let fixture = Fixture::new();
    let mut p = fixture.spawn("/").unwrap();
    let msg = p.loaded.initial_sp - 512;
    let service = p.ipc.allocate(1).unwrap();
    let other = p.ipc.allocate(1).unwrap();
    assert_eq!(p.ipc.insert(service, service, 20), 0);
    assert!(p.vm.write_u32(msg, 0x810));
    assert!(p.vm.write_u32(msg + 4, 0));
    assert!(p.vm.write_u32(msg + 8, service));
    assert_eq!(trap(&mut p, -24, &[0x103, msg, 0, msg + 16]), 0);
    let connection = p.vm.read_u32(msg + 16).unwrap();
    for (target, expected) in [(service, 0), (other, 20)] {
        let data: Vec<_> = [
            0x1513u32,
            40,
            MACH_PORT_TASK_SELF,
            0x9003,
            0,
            3240,
            0,
            1,
            connection,
            target,
        ]
        .into_iter()
        .flat_map(u32::to_le_bytes)
        .collect();
        assert!(p.vm.guest_write_bytes(msg, &data));
        assert_eq!(trap(&mut p, -31, &[msg, 3, 40, 64, 0x9003, 0, 0]), 0);
        assert_eq!(p.vm.read_u32(msg + 32), Some(expected));
    }
    let args = [0x103, connection as u64, 70, 1, other as u64, 21, msg];
    assert_eq!(trap(&mut p, -77, &args), 0);
    assert_eq!(p.ipc.ready_port(other), Ok(0));
    assert_eq!(p.ipc.deallocate(connection), 0);
    assert_eq!(
        p.ipc.mach_msg(&mut p.vm, 0, 0, msg, 128, other, 0x102, 0),
        0
    );
    assert_eq!(p.vm.read_u32(msg + 20), Some(70));
    assert_eq!(p.vm.read_u32(msg + 32), Some(1));
    assert_eq!(p.ipc.ready_port(other), Ok(0));
}

fn request(p: &mut DarwinProcess, msg: u64, id: u32, len: u32, name: u32) {
    let head = [
        0x8000_1513,
        len,
        MACH_PORT_TASK_SELF,
        0x9003,
        0,
        id,
        1,
        name,
        0,
        19 << 16,
        0,
        1,
    ];
    let mut bytes: Vec<_> = head.into_iter().flat_map(u32::to_le_bytes).collect();
    bytes.resize(len as usize, 0);
    assert!(p.vm.guest_write_bytes(msg, &bytes));
}

fn make_entry(p: &mut DarwinProcess, addr: u64, size: u64, flags: u32) -> Result<(u32, u64), u32> {
    let msg = p.loaded.initial_sp - 512;
    request(p, msg, 4817, 68, 0);
    assert!(p.vm.write_u64(msg + 48, size));
    assert!(p.vm.write_u64(msg + 56, addr));
    assert!(p.vm.write_u32(msg + 64, flags));
    assert_eq!(trap(p, -31, &[msg, 3, 68, 64, 0x9003, 0, 0]), 0);
    assert_eq!(p.vm.read_u32(msg + 20), Some(4917));
    if p.vm.read_u32(msg + 4) == Some(36) {
        return Err(p.vm.read_u32(msg + 32).unwrap());
    }
    assert_eq!(p.vm.read_u32(msg + 4), Some(56));
    assert_eq!(p.vm.read_u32(msg + 24), Some(1));
    Ok((
        p.vm.read_u32(msg + 28).unwrap(),
        p.vm.read_u64(msg + 48).unwrap(),
    ))
}

fn map_entry(
    p: &mut DarwinProcess,
    name: u32,
    size: u64,
    offset: u64,
    prot: u32,
) -> Result<u64, u32> {
    map_into(p, MACH_PORT_TASK_SELF, name, size, offset, prot)
}

fn map_into(
    p: &mut DarwinProcess,
    task: u32,
    name: u32,
    size: u64,
    offset: u64,
    prot: u32,
) -> Result<u64, u32> {
    map_with_copy(p, task, name, size, offset, prot, false)
}

fn map_with_copy(
    p: &mut DarwinProcess,
    task: u32,
    name: u32,
    size: u64,
    offset: u64,
    prot: u32,
    copy: bool,
) -> Result<u64, u32> {
    let msg = p.loaded.initial_sp - 512;
    request(p, msg, 4811, 100, name);
    assert!(p.vm.write_u32(msg + 8, task));
    assert!(p.vm.write_u64(msg + 56, size));
    assert!(p.vm.write_u32(msg + 72, 1)); // VM_FLAGS_ANYWHERE
    assert!(p.vm.write_u64(msg + 76, offset));
    assert!(p.vm.write_u32(msg + 84, u32::from(copy)));
    assert!(p.vm.write_u32(msg + 88, prot));
    assert!(p.vm.write_u32(msg + 92, prot));
    assert!(p.vm.write_u32(msg + 96, 2)); // VM_INHERIT_NONE
    assert_eq!(trap(p, -31, &[msg, 0x113, 100, 64, 0x9003, 1000, 0]), 0);
    assert_eq!(p.vm.read_u32(msg + 20), Some(4911));
    match p.vm.read_u32(msg + 32).unwrap() {
        0 => Ok(p.vm.read_u64(msg + 36).unwrap()),
        code => Err(code),
    }
}

const RW: u32 = PROT_READ | PROT_WRITE;
const NAMED_PURGEABLE_RW: u32 = 0x60003;

#[test]
fn remote_map_requires_task_control_and_shares_live_entry_pages() {
    let fixture = Fixture::new();
    let session = Session::start(env!("CARGO_BIN_EXE_wsm-sessiond")).unwrap();
    let mut client = fixture.spawn("/").unwrap();
    client.ipc = Client::connect(session.connect().unwrap()).unwrap();
    let inbox = client.ipc.allocate(1).unwrap();
    assert_eq!(client.ipc.publish("map-client", inbox), 0);
    let source = client.vm.map_anon(0, PAGE * 2, RW, false).unwrap();
    assert!(client.vm.write_u32(source, 11));
    assert!(client.vm.write_u32(source + PAGE, 22));
    let (entry, _) = make_entry(&mut client, source, PAGE * 2, RW).unwrap();
    let (read_only, _) = make_entry(&mut client, source, PAGE * 2, PROT_READ).unwrap();
    let connection = session.connect().unwrap();
    std::thread::scope(|scope| {
        let worker = scope.spawn(|| {
            let mut target = fixture.spawn("/").unwrap();
            target.ipc = Client::connect(connection).unwrap();
            let dest = target.ipc.lookup("map-client").unwrap();
            let reply = target.ipc.allocate(1).unwrap();
            let msg = target.loaded.initial_sp - 512;
            // COPY_SEND the target's own task control right. While waiting
            // for our send-once reply the worker services the remote map.
            let words = [
                0x8000_1513,
                44,
                dest,
                reply,
                0,
                71,
                1,
                MACH_PORT_TASK_SELF,
                0,
                19 << 16,
                target.ipc.pid(),
            ];
            let data: Vec<_> = words.into_iter().flat_map(u32::to_le_bytes).collect();
            assert!(target.vm.guest_write_bytes(msg, &data));
            assert_eq!(
                trap(
                    &mut target,
                    -31,
                    &[msg, 0x113, 44, 128, reply.into(), 15000, 0]
                ),
                0
            );
            assert_eq!(target.vm.read_u32(msg + 20), Some(72));
            let dst = target.vm.read_u64(msg + 24).unwrap();
            assert_eq!(target.vm.query_region(dst), Some((dst, PAGE, RW, RW)));
            assert_eq!(target.vm.read_u32(dst), Some(22));
            assert_eq!(target.vm.read_u32(dst + PAGE - 4), Some(33));
            assert!(target.vm.write_u32(dst, 44));
        });

        let msg = client.loaded.initial_sp - 512;
        assert_eq!(
            trap(
                &mut client,
                -31,
                &[msg, 0x102, 0, 128, inbox.into(), 10000, 0]
            ),
            0
        );
        assert_eq!(client.vm.read_u32(msg + 20), Some(71));
        let reply = client.vm.read_u32(msg + 8).unwrap();
        let control = client.vm.read_u32(msg + 28).unwrap();
        let pid = client.vm.read_u32(msg + 40).unwrap();
        assert_ne!(control, MACH_PORT_TASK_SELF);
        assert_eq!(trap(&mut client, -46, &[control.into(), msg]), 0);
        assert_eq!(client.vm.read_u32(msg), Some(pid));
        assert_eq!(trap(&mut client, -44, &[0x103, pid.into(), msg]), 0);
        let name = client.vm.read_u32(msg).unwrap();
        assert_ne!(name, control);
        // Neither a task name nor a receive-only port grants map authority.
        assert_eq!(map_into(&mut client, name, entry, PAGE, PAGE, RW), Err(17));
        assert_eq!(
            map_into(&mut client, control, inbox, PAGE, PAGE, RW),
            Err(17)
        );
        assert_eq!(
            map_into(&mut client, control, read_only, PAGE, PAGE, RW),
            Err(2)
        );
        assert_eq!(map_into(&mut client, control, entry, PAGE, 1, RW), Err(4));
        assert_eq!(client.ipc.refs(entry, 0), Ok(1));

        let dst = map_into(&mut client, control, entry, PAGE, PAGE, RW).unwrap();
        // The remote view outlives both memory-entry rights. Change a
        // word after mapping so a one-time copy could not satisfy the test.
        assert_eq!(client.ipc.deallocate(read_only), 0);
        assert_eq!(client.ipc.deallocate(entry), 0);
        assert!(client.vm.write_u32(source + 2 * PAGE - 4, 33));
        for (i, w) in [18, 32, reply, 0, 0, 72].into_iter().enumerate() {
            assert!(client.vm.write_u32(msg + i as u64 * 4, w));
        }
        assert!(client.vm.write_u64(msg + 24, dst));
        assert_eq!(trap(&mut client, -31, &[msg, 0x11, 32, 0, 0, 1000, 0]), 0);
        worker.join().unwrap();
        assert_eq!(client.vm.read_u32(source), Some(11));
        assert_eq!(client.vm.read_u32(source + PAGE), Some(44));
    });
}

#[test]
fn subpage_read_only_entry_shares_live_bytes_without_granting_writes() {
    let fixture = Fixture::new();
    let mut p = fixture.spawn("/").unwrap();
    let src = p.vm.map_anon(0, PAGE, RW, false).unwrap();
    assert!(p.vm.write_u32(src, 42));
    let (name, span) = make_entry(&mut p, src, 64, PROT_READ).unwrap();
    assert_eq!(span, PAGE);
    assert_eq!(map_entry(&mut p, name, 64, 0, RW), Err(2));
    let dst = map_entry(&mut p, name, 64, 0, PROT_READ).unwrap();
    assert_eq!(
        p.vm.query_region(dst),
        Some((dst, PAGE, PROT_READ, PROT_READ))
    );
    assert_eq!(p.vm.read_u32(dst), Some(42));
    assert!(!p.vm.write_u32(dst, 73));
    assert!(p.vm.protect(dst, PAGE, RW).is_err());
    assert!(p.vm.write_u32(src + PAGE - 4, 17));
    assert_eq!(p.vm.read_u32(dst + PAGE - 4), Some(17));
    assert_eq!(p.ipc.deallocate(name), 0);
}

#[test]
fn private_entry_maps_only_the_requested_range_and_isolates_writers() {
    let fixture = Fixture::new();
    let mut p = fixture.spawn("/").unwrap();
    let src = p.vm.map_anon(0, 2 * PAGE, RW, false).unwrap();
    assert!(p.vm.write_u32(src, 10));
    assert!(p.vm.write_u32(src + PAGE, 11));
    let (name, _) = make_entry(&mut p, src, PAGE * 2, 0x200043).unwrap();
    let private = |p: &mut DarwinProcess, offset| {
        map_with_copy(p, MACH_PORT_TASK_SELF, name, PAGE, offset, RW, true)
    };
    assert_eq!(private(&mut p, 1), Err(4));
    assert_eq!(private(&mut p, PAGE * 2), Err(4));
    let a = private(&mut p, PAGE).unwrap();
    assert_eq!(p.vm.read_u32(a), Some(11));
    assert!(p.vm.write_u32(a, 12));
    let b = private(&mut p, PAGE).unwrap();
    assert_eq!(p.vm.read_u32(b), Some(11));
    assert!(p.vm.write_u32(b, 13));
    let shared = map_entry(&mut p, name, PAGE, PAGE, RW).unwrap();
    assert_eq!(p.vm.read_u32(shared), Some(11));
    assert_eq!(p.ipc.deallocate(name), 0);
    assert_eq!(p.vm.read_u32(a), Some(12));
    assert_eq!(p.vm.read_u32(b), Some(13));
}

#[test]
fn masked_copy_is_detached_and_never_grants_extra_permissions() {
    let fixture = Fixture::new();
    let mut p = fixture.spawn("/").unwrap();
    let src = p.vm.map_anon(0, PAGE * 2, RW, false).unwrap();
    assert!(p.vm.write_u32(src, 41));
    let (copy, _) = make_entry(&mut p, src, PAGE, 0x200043).unwrap();
    let dst = map_entry(&mut p, copy, PAGE, 0, RW).unwrap();
    assert!(p.vm.write_u32(src, 42));
    assert_eq!(p.vm.read_u32(dst), Some(41));
    assert!(p.vm.write_u32(dst, 43));
    assert_eq!(p.vm.read_u32(src), Some(42));
    assert_eq!(p.ipc.deallocate(copy), 0);
    p.vm.protect(src + PAGE, PAGE, PROT_READ).unwrap();
    assert_eq!(make_entry(&mut p, src, PAGE * 2, 0x200003), Err(2));
    let (restricted, _) = make_entry(&mut p, src, PAGE * 2, 0x200043).unwrap();
    assert_eq!(map_entry(&mut p, restricted, PAGE, 0, RW), Err(2));
    assert!(map_entry(&mut p, restricted, PAGE * 2, 0, PROT_READ).is_ok());
    assert_eq!(p.ipc.deallocate(restricted), 0);
    p.vm.unmap(src + PAGE, PAGE);
    assert_eq!(make_entry(&mut p, src, PAGE * 2, 0x200043), Err(1));
}

#[test]
fn immutable_copy_entry_is_independent_of_live_shared_mappings() {
    let fixture = Fixture::new();
    let mut p = fixture.spawn("/").unwrap();
    let (source, _) = make_entry(&mut p, 0, PAGE, NAMED_PURGEABLE_RW).unwrap();
    let src = map_entry(&mut p, source, PAGE, 0, RW).unwrap();
    assert!(p.vm.write_u32(src, 11));
    let (copy, _) = make_entry(&mut p, src, PAGE, 0x200001).unwrap();
    assert!(p.vm.write_u32(src, 22));
    let dst = map_entry(&mut p, copy, PAGE, 0, PROT_READ).unwrap();
    assert_eq!(p.vm.read_u32(dst), Some(11));
    assert_eq!(map_entry(&mut p, copy, PAGE, 0, RW), Err(2));
    assert_eq!(make_entry(&mut p, src, PAGE, 0x600001), Err(4));
    assert_eq!(p.ipc.deallocate(copy), 0);
    assert_eq!(p.ipc.deallocate(source), 0);
}

#[test]
fn named_purgeable_entry_rounds_up_and_shares_zero_filled_storage() {
    let fixture = Fixture::new();
    let mut p = fixture.spawn("/").unwrap();
    let (name, span) = make_entry(&mut p, 0, PAGE + 1, NAMED_PURGEABLE_RW).unwrap();
    assert_eq!(span, PAGE * 2);
    let a = map_entry(&mut p, name, PAGE + 1, 0, RW).unwrap();
    let b = map_entry(&mut p, name, 1, PAGE, RW).unwrap();
    assert_ne!(a + PAGE, b);
    assert_eq!(p.vm.read_u64(b), Some(0));
    assert!(p.vm.write_u64(a + PAGE, 0x123456789));
    assert_eq!(p.vm.read_u64(b), Some(0x123456789));
    assert!(p.vm.write_u32(b + PAGE - 4, 73));
    assert_eq!(p.vm.read_u32(a + 2 * PAGE - 4), Some(73));
    assert_eq!(p.ipc.deallocate(name), 0);
}

#[test]
fn memory_entry_rejects_overflow_invalid_source_and_flags() {
    let fixture = Fixture::new();
    let mut p = fixture.spawn("/").unwrap();
    let initial = p.ipc.stats().unwrap().mappings;
    let src = p.vm.map_anon(0, PAGE, RW, false).unwrap();
    for (addr, size, flags) in [
        (0, 0, NAMED_PURGEABLE_RW),
        (0, u64::MAX, NAMED_PURGEABLE_RW),
        (src, u64::MAX, PROT_READ),
        (src + 1, 64, PROT_READ),
        (src, 64, NAMED_PURGEABLE_RW),
        (src, 64, 0),
        (src, 64, 7),
        (0, 1, NAMED_PURGEABLE_RW | 0x400000),
    ] {
        assert_eq!(make_entry(&mut p, addr, size, flags), Err(4));
    }
    assert_eq!(p.ipc.stats().unwrap().mappings, initial);
    let (name, span) = make_entry(&mut p, 0, 1, NAMED_PURGEABLE_RW).unwrap();
    assert_eq!(span, PAGE);
    for (size, offset) in [
        (0, 0),
        (u64::MAX, 0),
        (1, u64::MAX),
        (PAGE + 1, 0),
        (1, PAGE),
    ] {
        assert_eq!(map_entry(&mut p, name, size, offset, RW), Err(4));
    }
    assert_eq!(p.ipc.deallocate(name), 0);
    assert_eq!(p.ipc.stats().unwrap().mappings, initial);
}

#[test]
fn memory_entry_respects_bounds_and_survives_last_send_right() {
    let fixture = Fixture::new();
    let mut p = fixture.spawn("/").unwrap();
    let msg = p.loaded.initial_sp - 512;
    let page = 0x4000;
    let src = p.vm.map_anon(0, 2 * page, 3, false).unwrap();
    assert!(p.vm.write_u32(src + page, 42));
    let initial = p.ipc.stats().unwrap().mappings;
    request(&mut p, msg, 4817, 68, 0);
    assert!(p.vm.write_u64(msg + 48, 2 * page));
    assert!(p.vm.write_u64(msg + 56, src));
    assert!(p.vm.write_u32(msg + 64, 0x400043));
    assert_eq!(trap(&mut p, -31, &[msg, 3, 68, 64, 0x9003, 0, 0]), 0);
    assert_eq!(p.vm.read_u32(msg + 4), Some(56));
    assert_eq!(p.vm.read_u32(msg + 20), Some(4917));
    assert_eq!(p.vm.read_u32(msg + 24), Some(1));
    assert_eq!(p.vm.read_u64(msg + 48), Some(2 * page));
    let name = p.vm.read_u32(msg + 28).unwrap();
    assert_eq!(p.ipc.stats().unwrap().mappings, initial + 1);

    for (offset, max, expected) in [(2 * page, 3, 4), (page, 7, 2), (page, 3, 0)] {
        request(&mut p, msg, 4811, 100, name);
        assert!(p.vm.write_u64(msg + 56, page));
        assert!(p.vm.write_u32(msg + 72, 1));
        assert!(p.vm.write_u64(msg + 76, offset));
        assert!(p.vm.write_u32(msg + 88, 3));
        assert!(p.vm.write_u32(msg + 92, max));
        assert_eq!(trap(&mut p, -31, &[msg, 3, 100, 64, 0x9003, 0, 0]), 0);
        assert_eq!(p.vm.read_u32(msg + 32), Some(expected));
    }
    let dst = p.vm.read_u64(msg + 36).unwrap();
    assert_eq!(p.ipc.deallocate(name), 0);
    assert_eq!(p.ipc.stats().unwrap().mappings, initial);
    assert_eq!(p.vm.read_u32(dst), Some(42));
    assert!(p.vm.write_u32(dst, 73));
    assert_eq!(p.vm.read_u32(src + page), Some(73));
}
