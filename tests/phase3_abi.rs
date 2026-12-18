//! Independent replay of the macOS observations (excluding end markers) from
//! https://github.com/tiann/iDroid/tree/834398f123d02d449437b4c7cfeef511346d1b64/tests/abi
//! See portsets.c and semaphore.c for setup and expected/*.txt for the results.
#![cfg(all(windows, target_arch = "x86_64"))]

mod support;
use support::{Fixture, trap};
use wsm::{
    ipc::Client,
    runtime::{DarwinProcess, MACH_PORT_TASK_SELF},
    session::Session,
};

const RECEIVE: u32 = 1;
const PORT_SET: u32 = 3;
const MOVE_MEMBER: i32 = -20;
const INSERT_MEMBER: i32 = -22;
const EXTRACT_MEMBER: i32 = -23;
const TASK: u64 = MACH_PORT_TASK_SELF as u64;

// Replay one sequence against the direct API and the guest's ARM64 trap ABI.
enum Probe<'a> {
    Direct(Client),
    Guest(&'a mut DarwinProcess, u32),
}

impl Probe<'_> {
    fn allocate(&mut self, right: u32) -> u32 {
        match self {
            Self::Direct(c) => c.allocate(right).unwrap(),
            Self::Guest(p, _) => {
                let out = p.loaded.initial_sp - 256;
                assert_eq!(trap(p, -16, &[TASK, right as u64, out]), 0);
                p.vm.read_u32(out).unwrap()
            }
        }
    }

    fn status(&mut self, port: u32) -> (u32, u32) {
        match self {
            Self::Direct(c) => {
                let words = c.status(port).unwrap();
                (words.len() as u32, words[0])
            }
            Self::Guest(p, _) => {
                let out = p.loaded.initial_sp - 256;
                let count = out + 64;
                assert!(p.vm.write_u32(count, 10));
                assert_eq!(trap(p, -40, &[TASK, port as u64, 2, out, count]), 0);
                (p.vm.read_u32(count).unwrap(), p.vm.read_u32(out).unwrap())
            }
        }
    }

    fn member(&mut self, port: u32, set: u32, op: i32) -> u32 {
        match self {
            Self::Direct(c) => c.member(port, set, op),
            Self::Guest(p, _) => trap(p, op, &[TASK, port as u64, set as u64]) as u32,
        }
    }

    fn destroy_set(&mut self, set: u32) -> u32 {
        match self {
            Self::Direct(c) => c.modify(set, PORT_SET, -1),
            Self::Guest(p, _) => {
                trap(p, -19, &[TASK, set as u64, PORT_SET as u64, u64::MAX]) as u32
            }
        }
    }

    fn make_send(&mut self, port: u32) -> u32 {
        match self {
            Self::Direct(c) => c.insert(port, port, 20),
            Self::Guest(p, _) => trap(p, -21, &[TASK, port as u64, port as u64, 20]) as u32,
        }
    }

    fn semaphore(&mut self, op: i32, args: &[u64]) -> u32 {
        match self {
            Self::Direct(c) => c.semaphore(op, args),
            Self::Guest(p, _) => trap(p, op, args) as u32,
        }
    }

    fn semaphore_create(&mut self, policy: i32, value: i32) -> Result<u32, u32> {
        match self {
            Self::Direct(c) => c.semaphore_create(policy, value),
            Self::Guest(p, reply) => {
                semaphore_mig(p, *reply, 3418, [0, 1, policy as u32, value as u32])
            }
        }
    }

    fn semaphore_destroy(&mut self, name: u32) -> u32 {
        match self {
            Self::Direct(c) => c.semaphore_destroy(name),
            Self::Guest(p, reply) => {
                semaphore_mig(p, *reply, 3419, [1, name, 0, 17 << 16]).unwrap_or_else(|kr| kr)
            }
        }
    }
}

fn semaphore_mig(p: &mut DarwinProcess, reply: u32, id: u32, body: [u32; 4]) -> Result<u32, u32> {
    let msg = p.loaded.initial_sp - 256;
    let descriptors = u64::from(id == 3419);
    let bits = 0x1513 | ((descriptors as u32) << 31);
    let bytes: Vec<_> = [bits, 40, MACH_PORT_TASK_SELF, reply, 0, id]
        .into_iter()
        .chain(body)
        .flat_map(u32::to_le_bytes)
        .collect();
    assert!(p.vm.guest_write_bytes(msg, &bytes));
    let local = (reply as u64) << 32;
    let args = [
        msg,
        0x2_0000_0003,
        (40 << 32) | bits as u64,
        local | TASK,
        (id as u64) << 32,
        local | descriptors,
        64,
        0,
    ];
    let kr = trap(p, -47, &args) as u32;
    if kr != 0 {
        return Err(kr);
    }
    assert_eq!(p.vm.read_u32(msg + 20), Some(id + 100));
    if p.vm.read_u32(msg).unwrap() & 0x8000_0000 != 0 {
        assert_eq!(id, 3418);
        assert_eq!(p.vm.read_u32(msg + 24), Some(1));
        return Ok(p.vm.read_u32(msg + 28).unwrap());
    }
    match p.vm.read_u32(msg + 32).unwrap() {
        0 if id == 3419 => Ok(0),
        kr => Err(kr),
    }
}

fn portsets(client: &mut Probe) {
    let port = client.allocate(RECEIVE);
    let other = client.allocate(RECEIVE);
    let [a, b, c] = std::array::from_fn(|_| client.allocate(PORT_SET));
    let check_status = |client: &mut Probe, expected| {
        assert_eq!(client.status(port), (10, expected));
    };

    // Observations 1–8. mps_pset encodes membership as a boolean.
    check_status(client, 0);
    assert_eq!(client.member(port, a, INSERT_MEMBER), 0);
    check_status(client, 1);
    assert_eq!(client.member(port, b, INSERT_MEMBER), 0);
    check_status(client, 1);
    assert_eq!(client.member(port, b, INSERT_MEMBER), 11);
    assert_eq!(client.member(port, other, INSERT_MEMBER), 17);
    assert_eq!(client.member(a, b, INSERT_MEMBER), 17);

    // Observations 9–16. A move replaces all existing memberships.
    assert_eq!(client.member(port, b, EXTRACT_MEMBER), 0);
    assert_eq!(client.member(port, b, EXTRACT_MEMBER), 12);
    check_status(client, 1);
    assert_eq!(client.member(port, b, INSERT_MEMBER), 0);
    assert_eq!(client.member(port, c, MOVE_MEMBER), 0);
    check_status(client, 1);
    assert_eq!(client.member(port, 0, MOVE_MEMBER), 0);
    check_status(client, 0);
    assert_eq!(client.member(port, 0, MOVE_MEMBER), 12);

    // Observations 17–18. The receive right survives set destruction.
    assert_eq!(client.member(port, b, INSERT_MEMBER), 0);
    assert_eq!(client.destroy_set(b), 0);
    check_status(client, 0);
}

const SIGNAL: i32 = -33;
const SIGNAL_ALL: i32 = -34;
const WAIT_SIGNAL: i32 = -37;
const TIMED_WAIT: i32 = -38;
const TIMED_WAIT_SIGNAL: i32 = -39;

fn semaphore(client: &mut Probe) {
    // Observations 1–13. Both policy and initial count are checked.
    assert_eq!(client.semaphore_create(0, -1), Err(4));
    for policy in [1, 2, 3, 4, 5, 6, 7, 8, 16, 99, -1] {
        let created = client.semaphore_create(policy, 0);
        if matches!(policy, 2 | 4 | 6) {
            assert_eq!(client.semaphore_destroy(created.unwrap()), 0);
        } else {
            assert_eq!(created, Err(4), "policy {policy}");
        }
    }
    let sem = u64::from(client.semaphore_create(0, 0).unwrap());
    let task = u64::from(MACH_PORT_TASK_SELF);

    // Observations 14–18. A broadcast without waiters leaves no credit.
    assert_eq!(client.semaphore(TIMED_WAIT, &[sem, 0, 0]), 49);
    assert_eq!(client.semaphore(SIGNAL, &[sem]), 0);
    assert_eq!(client.semaphore(TIMED_WAIT, &[sem, 0, 0]), 0);
    assert_eq!(client.semaphore(SIGNAL_ALL, &[sem]), 0);
    assert_eq!(client.semaphore(TIMED_WAIT, &[sem, 0, 0]), 49);

    // Observations 19–26. Lookups precede mutation, including for aliased names.
    let other = u64::from(client.semaphore_create(0, 0).unwrap());
    assert_eq!(client.semaphore(WAIT_SIGNAL, &[task, other]), 20);
    assert_eq!(client.semaphore(TIMED_WAIT, &[other, 0, 0]), 49);
    assert_eq!(client.semaphore(TIMED_WAIT_SIGNAL, &[sem, task, 0, 0]), 20);
    assert_eq!(client.semaphore(TIMED_WAIT_SIGNAL, &[task, 0, 0, 0]), 15);
    assert_eq!(client.semaphore(TIMED_WAIT_SIGNAL, &[sem, other, 0, 0]), 49);
    assert_eq!(client.semaphore(TIMED_WAIT, &[other, 0, 0]), 0);
    assert_eq!(client.semaphore(TIMED_WAIT_SIGNAL, &[sem, sem, 0, 0]), 49);
    assert_eq!(client.semaphore(TIMED_WAIT, &[sem, 0, 0]), 0);

    // Observations 27–31. Invalid nanoseconds take priority over port lookup.
    let bad = 1_000_000_000;
    assert_eq!(client.semaphore(SIGNAL, &[sem]), 0);
    assert_eq!(client.semaphore(TIMED_WAIT, &[sem, 0, bad]), 18);
    assert_eq!(
        client.semaphore(TIMED_WAIT_SIGNAL, &[sem, other, 0, bad]),
        18
    );
    assert_eq!(client.semaphore(TIMED_WAIT_SIGNAL, &[task, 0, 0, bad]), 18);
    assert_eq!(client.semaphore(TIMED_WAIT, &[sem, 0, 0]), 0);
    assert_eq!(client.semaphore(TIMED_WAIT, &[other, 0, 0]), 49);
    assert_eq!(client.semaphore_destroy(other as u32), 0);

    // Observations 32–42. Distinguish wrong object, missing send right and unknown name.
    let recv = client.allocate(RECEIVE);
    for (name, code) in [(task, 20), (u64::from(recv), 17)] {
        assert_eq!(client.semaphore(SIGNAL, &[name]), code);
        assert_eq!(client.semaphore(SIGNAL_ALL, &[name]), code);
        assert_eq!(client.semaphore(TIMED_WAIT, &[name, 0, 0]), code);
    }
    assert_eq!(client.make_send(recv), 0);
    assert_eq!(client.semaphore(SIGNAL, &[u64::from(recv)]), 20);
    let set = u64::from(client.allocate(PORT_SET));
    assert_eq!(client.semaphore(SIGNAL, &[set]), 17);
    assert_eq!(client.semaphore(SIGNAL, &[0]), 15);
    assert_eq!(client.semaphore(SIGNAL, &[0x7fff03]), 15);
    assert_eq!(client.semaphore(TIMED_WAIT, &[0x7fff03, 0, 0]), 15);

    // Observations 43–45. On macOS a repeated destroy fails during MIG send.
    assert_eq!(client.semaphore_destroy(sem as u32), 0);
    assert_eq!(client.semaphore(SIGNAL, &[sem]), 15);
    assert_eq!(client.semaphore_destroy(sem as u32), 0x1000_000a);
}

#[test]
fn portsets_18_observations() {
    portsets(&mut Probe::Direct(Client::default()));
}

#[test]
fn semaphore_45_observations() {
    semaphore(&mut Probe::Direct(Client::default()));
}

#[test]
fn replay_both_through_sessiond() {
    let session = Session::start(env!("CARGO_BIN_EXE_wsm-sessiond")).unwrap();
    let new_task = || Probe::Direct(Client::connect(session.connect().unwrap()).unwrap());
    portsets(&mut new_task());
    semaphore(&mut new_task());
}

#[test]
fn replay_both_through_arm64_svc_and_mach_msg2() {
    let fixture = Fixture::new();
    let mut p = fixture.spawn("/").unwrap();
    let reply = trap(&mut p, -26, &[]) as u32;
    let mut probe = Probe::Guest(&mut p, reply);
    portsets(&mut probe);
    semaphore(&mut probe);
}
