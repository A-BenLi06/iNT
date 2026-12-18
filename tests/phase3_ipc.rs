//! Two Windows workers and an independent wsm-sessiond. Exercise the same
//! guest buffers, descriptor conversion and service used by DarwinProcess.
#![cfg(all(windows, target_arch = "x86_64"))]
use std::process::{Child, Command};
use std::time::{Duration, Instant};
use windows_sys::Win32::Foundation::CloseHandle;
use windows_sys::Win32::System::Threading::{
    GetProcessHandleCount, OpenProcess, PROCESS_QUERY_INFORMATION,
};
use wsm::{
    ipc::Client,
    session::Session,
    shared::SharedMapping,
    vm::{GUEST_PAGE_SIZE, VmSpace},
};

mod support;
use support::{Fixture, trap};
use wsm::runtime::DarwinProcess;

const BUF: u64 = 0x2_0010_0000;
const MEM: u64 = 0x1_0100_0000;
const SIZE: usize = 16 * 1024 * 1024;
fn vm() -> VmSpace {
    let mut vm = VmSpace::new();
    vm.map_anon_fixed(BUF, GUEST_PAGE_SIZE, 3, 3).unwrap();
    vm
}
fn header(vm: &mut VmSpace, bits: u32, dest: u32, reply: u32, id: u32) {
    for (i, v) in [bits, 0, dest, reply, 0, id].into_iter().enumerate() {
        assert!(vm.write_u32(BUF + i as u64 * 4, v));
    }
}
fn recv(c: &mut Client, vm: &mut VmSpace, name: u32) -> u32 {
    assert_eq!(c.mach_msg(vm, 0, 0, BUF, 512, name, 0x102, 10000), 0);
    vm.read_u32(BUF + 20).unwrap()
}
fn send(c: &mut Client, vm: &mut VmSpace, len: u32) -> u32 {
    c.mach_msg(vm, BUF, len, 0, 0, 0, 0x11, 0)
}
fn pattern() -> Vec<u8> {
    (0..SIZE)
        .map(|i| (i ^ (i >> 11) ^ (i >> 18)) as u8)
        .collect()
}

fn guest_send(proc: &mut DarwinProcess, len: u32) -> u32 {
    trap(proc, -31, &[BUF, 0x11, len as u64, 0, 0, 0, 0]) as u32
}
fn guest_receive(proc: &mut DarwinProcess, name: u32) -> u32 {
    assert_eq!(
        trap(proc, -31, &[BUF, 0x102, 0, 512, name as u64, 10000, 0]),
        0
    );
    proc.vm.read_u32(BUF + 20).unwrap()
}
fn server() {
    // The parent owns the fixture directory so force-killing this process
    // cannot strand the synthetic guest files.
    let fixture =
        std::mem::ManuallyDrop::new(Fixture(std::env::var_os("WSM_TEST_PEER").unwrap().into()));
    let mut b = fixture.spawn("/").unwrap();
    b.vm.map_anon_fixed(BUF, GUEST_PAGE_SIZE, 3, 3).unwrap();
    let inbox = b.ipc.allocate(1).unwrap();
    let set = b.ipc.allocate(3).unwrap();
    assert_eq!(b.ipc.member(inbox, set, -22), 0);
    assert_eq!(b.ipc.publish("inbox", inbox), 0);
    assert_eq!(guest_receive(&mut b, set), 77);
    assert_eq!(b.vm.read_u32(BUF + 12), Some(inbox));
    assert_eq!(b.vm.read_u32(BUF), Some(0x80001112));
    let once = b.vm.read_u32(BUF + 8).unwrap();
    let callback = b.vm.read_u32(BUF + 28).unwrap();
    assert_eq!(b.ipc.port_type(once), Ok(1 << 18));
    assert_eq!(b.ipc.port_type(callback), Ok(1 << 16));
    let addr = b.vm.read_u64(BUF + 40).unwrap();
    assert_ne!(addr, MEM);
    let mut bytes = vec![0; SIZE];
    assert!(b.vm.guest_read_bytes(addr, &mut bytes));
    assert!(bytes == pattern());
    // Mutate every guest page to prove the section is shared end to end.
    for i in (0..SIZE).step_by(GUEST_PAGE_SIZE as usize) {
        assert!(b.vm.write_u32(addr + i as u64, !(i as u32)));
    }
    header(&mut b.vm, 18, once, 0, 78);
    assert_eq!(guest_send(&mut b, 24), 0);
    assert_eq!(guest_send(&mut b, 24), 0x10000003);
    header(&mut b.vm, 19, callback, 0, 79);
    assert_eq!(guest_send(&mut b, 24), 0);
    // The daemon must observe EOF even while dispatch is sleeping.
    let sem = b.ipc.semaphore_create(0, 0).unwrap();
    panic!("unexpected wake {}", trap(&mut b, -36, &[sem as u64]));
}
struct Worker(Child);
impl Drop for Worker {
    fn drop(&mut self) {
        let _ = self.0.kill();
        let _ = self.0.wait();
    }
}
fn handles(pid: u32) -> u32 {
    unsafe {
        let process = OpenProcess(PROCESS_QUERY_INFORMATION, 0, pid);
        assert!(!process.is_null());
        let mut count = 0;
        let ok = GetProcessHandleCount(process, &mut count);
        CloseHandle(process);
        assert_ne!(ok, 0);
        count
    }
}
fn until(mut check: impl FnMut() -> bool) {
    let stop = Instant::now() + Duration::from_secs(10);
    while !check() {
        assert!(
            Instant::now() < stop,
            "no progress in worker handshake or cleanup"
        );
        std::thread::sleep(Duration::from_millis(10));
    }
}
#[test]
fn cross_process_ool_and_forced_exit() {
    if std::env::var_os("WSM_TEST_PEER").is_some() {
        return server();
    }
    let session = Session::start(env!("CARGO_BIN_EXE_wsm-sessiond")).unwrap();
    let fixture = Fixture::new();
    let mut a = fixture.spawn("/").unwrap();
    a.ipc = Client::connect(session.connect().unwrap()).unwrap();
    a.vm.map_anon_fixed(BUF, GUEST_PAGE_SIZE, 3, 3).unwrap();
    let notify = a.ipc.allocate(1).unwrap();
    let reply = a.ipc.allocate(1).unwrap();
    let callback = a.ipc.allocate(1).unwrap();
    assert_eq!(a.ipc.insert(callback, callback, 20), 0);
    let baseline = a.ipc.stats().unwrap();
    let before = handles(session.id());
    for _ in 0..3 {
        let mut command = Command::new(std::env::current_exe().unwrap());
        command
            .args([
                "--exact",
                "cross_process_ool_and_forced_exit",
                "--nocapture",
            ])
            .env("WSM_TEST_PEER", &fixture.0);
        let mut b = Worker(session.configure(&mut command).spawn().unwrap());
        let mut dest = 0;
        until(|| {
            assert!(b.0.try_wait().unwrap().is_none());
            if let Ok(n) = a.ipc.lookup("inbox") {
                dest = n;
                true
            } else {
                false
            }
        });
        assert_eq!(
            trap(
                &mut a,
                -77,
                &[0x103, dest as u64, 72, 1, notify as u64, 21, BUF]
            ),
            0
        );
        a.vm.map_anon_fixed(MEM, SIZE as u64, 3, 3).unwrap();
        assert!(a.vm.guest_write_bytes(MEM, &pattern()));
        let prepare = |vm: &mut VmSpace| {
            header(vm, 0x80001513, dest, reply, 77);
            vm.write_u32(BUF + 24, 2);
            vm.write_u32(BUF + 28, callback);
            vm.write_u32(BUF + 32, 0);
            vm.write_u32(BUF + 36, 19 << 16);
            vm.write_u64(BUF + 40, MEM);
            vm.write_u32(BUF + 48, 0x01000100);
            vm.write_u32(BUF + 52, SIZE as u32);
        };
        prepare(&mut a.vm);
        assert_eq!(guest_send(&mut a, 56), 0);
        assert_eq!(guest_receive(&mut a, reply), 78);
        assert_eq!(guest_receive(&mut a, callback), 79);
        for i in (0..SIZE).step_by(GUEST_PAGE_SIZE as usize) {
            assert_eq!(a.vm.read_u32(MEM + i as u64), Some(!(i as u32)));
        }
        until(|| a.ipc.stats().unwrap().waiters == 1);
        // Leave another section reference and two rights in an orphaned queue.
        prepare(&mut a.vm);
        assert_eq!(guest_send(&mut a, 56), 0);
        let name = a.vm.shared_mapping(MEM, SIZE).unwrap().name().to_owned();
        a.vm.unmap(MEM, SIZE as u64);
        assert_eq!(a.ipc.stats().unwrap().mappings, 1);
        b.0.kill().unwrap();
        assert!(!b.0.wait().unwrap().success());
        assert_eq!(guest_receive(&mut a, notify), 72);
        assert_eq!(a.vm.read_u32(BUF + 32), Some(dest));
        assert_eq!(a.ipc.port_type(dest), Ok(1 << 20));
        assert_eq!(a.ipc.refs(dest, 4), Ok(2));
        assert_eq!(a.ipc.modify(dest, 4, -2), 0);
        assert_eq!(
            a.ipc.mach_msg(&mut a.vm, 0, 0, BUF, 128, notify, 0x102, 0),
            0x10004003
        );
        assert_eq!(a.ipc.stats().unwrap(), baseline);
        assert!(SharedMapping::open(&name, SIZE).is_err());
        until(|| handles(session.id()) <= before);
    }
}

#[test]
fn voucher_send_dispositions_commit_only_on_successful_send() {
    let fixture = Fixture::new();
    let mut p = fixture.spawn("/").unwrap();
    p.vm.map_anon_fixed(BUF, GUEST_PAGE_SIZE, 3, 3).unwrap();
    let inbox = p.ipc.allocate(1).unwrap();
    assert_eq!(trap(&mut p, -70, &[0x303, 0, 0, BUF]), 0);
    let voucher = p.vm.read_u32(BUF).unwrap();
    assert_eq!(p.ipc.refs(voucher, 0), Ok(1));

    // A bad reply right fails after staging the voucher move.
    header(&mut p.vm, 0x11_1314, inbox, inbox, 90);
    assert!(p.vm.write_u32(BUF + 16, voucher));
    assert_eq!(guest_send(&mut p, 24), 0x1000_0009);
    assert_eq!(p.ipc.refs(voucher, 0), Ok(1));

    for (disposition, refs) in [(19, 1), (17, 0)] {
        header(&mut p.vm, disposition << 16 | 20, inbox, 0, 91);
        assert!(p.vm.write_u32(BUF + 16, voucher));
        assert_eq!(guest_send(&mut p, 24), 0);
        assert_eq!(p.ipc.refs(voucher, 0), Ok(refs));
        assert_eq!(guest_receive(&mut p, inbox), 91);
        // Without MACH_RCV_VOUCHER the sender's name must not leak.
        assert_eq!(p.vm.read_u32(BUF), Some(17 << 8));
        assert_eq!(p.vm.read_u32(BUF + 16), Some(0));
    }
    header(&mut p.vm, 19 << 16 | 20, inbox, 0, 92);
    assert!(p.vm.write_u32(BUF + 16, voucher));
    assert_eq!(guest_send(&mut p, 24), 0x1000_0005);
}

#[test]
fn direct_workers_use_inits_registered_server_when_bootstrap_is_cleared() {
    let session = Session::start(env!("CARGO_BIN_EXE_wsm-sessiond")).unwrap();
    let connect = || Client::connect(session.connect().unwrap()).unwrap();
    let mut init = connect();
    init.claim_init().unwrap();
    let server = init.allocate(1).unwrap();
    let explicit = init.allocate(1).unwrap();
    assert_eq!(init.insert(server, server, 20), 0);
    assert_eq!(init.insert(explicit, explicit, 20), 0);
    assert_eq!(init.register_ports([server, 0, 0]), 0);
    init.set_bootstrap(explicit).unwrap();
    let first = connect();
    init.set_bootstrap(0).unwrap();
    assert_eq!(init.bootstrap(), Ok(0));
    let second = connect();

    // Confirm the destination in init's namespace, since port names are local.
    let mut m = vm();
    for (mut worker, expected) in [(first, explicit), (second, server)] {
        assert_eq!(worker.registered_port(0), Ok(0));
        let dest = worker.bootstrap().unwrap();
        assert_eq!(worker.port_type(dest), Ok(1 << 16));
        header(&mut m, 19, dest, 0, 93);
        assert_eq!(send(&mut worker, &mut m, 24), 0);
        assert_eq!(recv(&mut init, &mut m, expected), 93);
    }
}

#[test]
fn rights_rollback_receive_transfer_and_queue_limits() {
    let mut c = Client::default();
    let baseline = c.stats().unwrap();
    let mut m = vm();
    let dest = c.allocate(1).unwrap();
    let p = c.allocate(1).unwrap();
    assert_eq!(c.insert(p, p, 20), 0);
    header(&mut m, 0x80000014, dest, 0, 9);
    m.write_u32(BUF + 24, 2);
    m.write_u32(BUF + 28, p);
    m.write_u32(BUF + 36, 17 << 16);
    m.write_u32(BUF + 40, p);
    m.write_u32(BUF + 48, 17 << 16);
    assert_eq!(send(&mut c, &mut m, 52), 0x1000000a);
    assert_eq!(c.refs(p, 0), Ok(1));
    assert_eq!(c.set_qlimit(dest, 1), 0);
    m.write_u32(BUF + 48, 16 << 16);
    assert_eq!(send(&mut c, &mut m, 52), 0);
    assert_eq!(c.port_type(p), Err(15));
    assert_eq!(send(&mut c, &mut m, 52), 0x10000004);
    assert_eq!(
        c.mach_msg(&mut m, 0, 0, BUF, 32, dest, 0x106, 0),
        0x10004004
    );
    assert_eq!(m.read_u32(BUF + 4), Some(52));
    assert_eq!(recv(&mut c, &mut m, dest), 9);
    let n = m.read_u32(BUF + 28).unwrap();
    assert_eq!(m.read_u32(BUF + 40), Some(n));
    assert_eq!(c.port_type(n), Ok(3 << 16));
    assert_eq!(c.destroy(n), 0);
    assert_eq!(c.destroy(dest), 0);
    assert_eq!(c.stats().unwrap(), baseline);
}
#[test]
fn copyout_fault_drops_in_flight_receivers_and_releases_rights() {
    let mut c = Client::default();
    let mut m = vm();
    let dest = c.allocate(1).unwrap();
    let reply = c.allocate(1).unwrap();
    let before = c.stats().unwrap();
    let port = c.allocate(1).unwrap();
    header(&mut m, 0x80001414, dest, reply, 42);
    m.write_u32(BUF + 24, 1);
    m.write_u32(BUF + 28, port);
    m.write_u32(BUF + 36, 16 << 16);
    assert_eq!(send(&mut c, &mut m, 40), 0);
    assert_eq!(c.mach_msg(&mut m, 0, 0, 0, 128, dest, 0x102, 0), 0x10004008);
    assert_eq!(c.refs(reply, 0), Ok(0));
    assert_eq!(c.stats().unwrap(), before);
}

#[test]
fn replacing_and_cancelling_a_dead_name_request_returns_the_previous_once_right() {
    let mut c = Client::default();
    let mut m = vm();
    let port = c.allocate(1).unwrap();
    let notify = c.allocate(1).unwrap();
    assert_eq!(c.insert(port, port, 20), 0);
    assert_eq!(c.request_dead_name(port, notify, 21), Ok(0));
    let old = c.request_dead_name(port, notify, 21).unwrap();
    assert_eq!(c.port_type(old), Ok(1 << 18));
    assert_eq!(c.deallocate(old), 0);
    let cancelled = c.request_dead_name(port, 0, 0).unwrap();
    assert_eq!(c.port_type(cancelled), Ok(1 << 18));
    assert_eq!(c.modify(port, 1, -1), 0);
    assert_eq!(c.refs(port, 4), Ok(1));
    assert_eq!(c.request_dead_name(port, cancelled, 18), Ok(0));
    assert_eq!(c.refs(port, 4), Ok(2));
    assert_eq!(c.port_type(cancelled), Err(15));
    assert_eq!(recv(&mut c, &mut m, notify), 72);
    assert_eq!(m.read_u32(BUF + 32), Some(port));
}

#[test]
fn semaphore_send_right_wakes_a_waiter_and_destruction_terminates_a_wait() {
    let session = Session::start(env!("CARGO_BIN_EXE_wsm-sessiond")).unwrap();
    let connect = || Client::connect(session.connect().unwrap()).unwrap();
    let (mut a, mut b) = (connect(), connect());
    let mut m = vm();
    let sem = a.semaphore_create(0, 0).unwrap();
    let inbox = b.allocate(1).unwrap();
    assert_eq!(b.publish("semaphore_receiver", inbox), 0);
    let dest = a.lookup("semaphore_receiver").unwrap();
    header(&mut m, 0x80000013, dest, 0, 99);
    m.write_u32(BUF + 24, 1);
    m.write_u32(BUF + 28, sem);
    m.write_u32(BUF + 36, 19 << 16);
    assert_eq!(send(&mut a, &mut m, 40), 0);
    assert_eq!(recv(&mut b, &mut m, inbox), 99);
    let remote = m.read_u32(BUF + 28).unwrap();
    for broadcast in [false, true] {
        std::thread::scope(|scope| {
            let waiter = scope.spawn(|| b.semaphore(-38, &[remote as u64, 10, 0]));
            until(|| a.stats().unwrap().waiters == 1);
            if broadcast {
                assert_eq!(a.semaphore(-34, &[sem as u64]), 0);
            } else {
                assert_eq!(a.semaphore(-33, &[sem as u64]), 0);
            }
            assert_eq!(waiter.join().unwrap(), 0);
        });
    }
    std::thread::scope(|scope| {
        let waiter = scope.spawn(|| b.semaphore(-38, &[remote as u64, 10, 0]));
        until(|| a.stats().unwrap().waiters == 1);
        assert_eq!(a.semaphore_destroy(sem), 0);
        assert_eq!(waiter.join().unwrap(), 37);
    });
    assert_eq!(b.port_type(remote), Ok(1 << 20));
}
