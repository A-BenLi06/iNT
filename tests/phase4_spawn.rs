//! Exercise Darwin's LP64 spawn ABI through guest SVCs and real worker processes.
#![cfg(all(windows, target_arch = "x86_64"))]
mod support;

use std::fs;
use support::{Fixture, build_synthetic_macho64, trap};
use wsm::loader::DEFAULT_EXE_BASE;
use wsm::runtime::DarwinProcess;

const SVC: u32 = 0xd400_1001;
const ACTION_SIZE: u64 = 1040;
const SETEXEC: u16 = 0x40;
const CLOEXEC_DEFAULT: u16 = 0x4000;

fn mov(reg: u32, value: u32) -> u32 {
    0xd280_0000 | (value << 5) | reg
}

fn install(f: &Fixture, body: &[u32]) {
    let mut program = body.to_vec();
    program.extend([mov(16, 1), SVC]); // exit(x0)
    let image = build_synthetic_macho64(
        DEFAULT_EXE_BASE,
        &program,
        None,
        Some(DEFAULT_EXE_BASE + 0x1000),
    );
    fs::write(f.0.join("rootfs/bin/child"), image).unwrap();
}

// Stage a full descriptor and the variable-length file actions array.
fn request(p: &mut DarwinProcess, flags: u16, count: u32) -> [u64; 5] {
    let base = p.loaded.initial_sp - 8192;
    let path = base + 32;
    let desc = base + 128;
    let attr = base + 384;
    let actions = base + 1024;
    assert!(p.vm.guest_write_bytes(base, &[0; 8192]));
    assert!(p.vm.guest_write_bytes(path, b"/bin/child\0"));
    assert!(p.vm.write_u64(desc, 256));
    assert!(p.vm.write_u64(desc + 8, attr));
    assert!(p.vm.guest_write_bytes(attr, &flags.to_le_bytes()));
    if count > 0 {
        assert!(p.vm.write_u64(desc + 16, 8 + ACTION_SIZE * u64::from(count)));
        assert!(p.vm.write_u64(desc + 24, actions));
        assert!(p.vm.write_u32(actions, count));
        assert!(p.vm.write_u32(actions + 4, count));
    }
    [base, path, desc, 0, 0]
}

fn action(p: &mut DarwinProcess, args: &[u64; 5], i: u64, kind: u32, fd: u32) -> u64 {
    let array = p.vm.read_u64(args[2] + 24).unwrap();
    let item = array + 8 + i * ACTION_SIZE;
    assert!(p.vm.write_u32(item, kind));
    assert!(p.vm.write_u32(item + 4, fd));
    item + 8
}

#[test]
fn child_getppid_and_wait4_reap_exactly_once() {
    let f = Fixture::new();
    install(&f, &[mov(16, 39), SVC]); // getppid()
    let mut p = f.spawn("/").unwrap();
    let args = request(&mut p, 0, 0);
    assert_eq!(trap(&mut p, 244, &args), 0);
    let child = p.vm.read_u32(args[0]).unwrap();
    assert_ne!(child, p.ipc.pid());
    assert_ne!(child, 0);
    let status = args[0] + 8;
    let wait = [u64::from(child), status, 0, 0];
    assert_eq!(trap(&mut p, 7, &wait), child as i32);
    assert_eq!(p.vm.read_u32(status), Some((p.ipc.pid() & 255) << 8));
    assert_eq!(trap(&mut p, 7, &wait), 10); // ECHILD
    assert_ne!(p.ctx.nzcv & (1 << 29), 0);
}

#[test]
fn ordered_chdir_open_dup2_close_redirect_child_only() {
    let f = Fixture::new();
    install(
        &f,
        &[
            mov(0, 1),
            0xf940_07e1, // ldr x1,[sp,#8] (argv[0] of a static image)
            mov(2, 5),
            mov(16, 4),
            SVC, // write(1, argv[0], 5)
        ],
    );
    let mut p = f.spawn("/").unwrap();
    let mut args = request(&mut p, CLOEXEC_DEFAULT, 4);
    args[3] = args[0] + 768;
    assert!(p.vm.write_u64(args[3], args[3] + 32));
    assert!(p.vm.guest_write_bytes(args[3] + 32, b"alias\0"));
    let chdir = action(&mut p, &args, 0, 5, 0);
    assert!(p.vm.guest_write_bytes(chdir, b"/tmp\0"));
    let open = action(&mut p, &args, 1, 0, 7);
    assert!(p.vm.write_u32(open, 0x601)); // O_CREAT | O_TRUNC | O_WRONLY
    assert!(p.vm.guest_write_bytes(open + 4, &0o600u16.to_le_bytes()));
    assert!(p.vm.guest_write_bytes(open + 6, b"out\0"));
    let dup = action(&mut p, &args, 2, 2, 7);
    assert!(p.vm.write_u32(dup, 1));
    action(&mut p, &args, 3, 1, 7);
    assert_eq!(trap(&mut p, 244, &args), 0);
    let child = p.vm.read_u32(args[0]).unwrap();
    let status = args[0] + 8;
    assert_eq!(trap(&mut p, 400, &[u64::MAX, status, 0, 0]), child as i32);
    assert_eq!(p.vm.read_u32(status), Some(5 << 8));
    assert_eq!(
        fs::read(f.0.join("Data/private/tmp/out")).unwrap(),
        b"alias"
    );
    assert_eq!(p.cwd, "/");
    assert_eq!(trap(&mut p, 92, &[7, 1, 0]), 9); // EBADF
    assert_eq!(trap(&mut p, 92, &[1, 1, 0]), 0);
}

#[test]
fn cloexec_default_keeps_only_explicit_inherit_actions() {
    let f = Fixture::new();
    install(
        &f,
        &[
            mov(0, 1),
            mov(1, 1),
            mov(16, 92),
            SVC,         // fcntl(1, F_GETFD) must return 0
            0xaa00_03f3, // mov x19, x0
            mov(0, 2),
            mov(1, 1),
            mov(16, 92),
            SVC,         // fcntl(2, F_GETFD) must fail with EBADF
            0x8b13_1000, // add x0, x0, x19, lsl #4 (one nibble per result)
        ],
    );
    let mut p = f.spawn("/").unwrap();
    assert_eq!(trap(&mut p, 92, &[1, 2, 1]), 0); // F_SETFD, FD_CLOEXEC
    let args = request(&mut p, CLOEXEC_DEFAULT, 1);
    action(&mut p, &args, 0, 3, 1); // PSFA_INHERIT
    assert_eq!(trap(&mut p, 244, &args), 0);
    let child = p.vm.read_u32(args[0]).unwrap();
    let status = args[0] + 8;
    assert_eq!(
        trap(&mut p, 7, &[u64::from(child), status, 0, 0]),
        child as i32
    );
    assert_eq!(p.vm.read_u32(status), Some(9 << 8));
    assert_eq!(trap(&mut p, 92, &[1, 1, 0]), 1);
    assert_eq!(trap(&mut p, 92, &[2, 1, 0]), 0);
}

#[test]
fn execve_and_setexec_preserve_pid_and_replace_stack_and_entry() {
    let f = Fixture::new();
    install(&f, &[mov(16, 20), SVC]); // getpid()
    for number in [59, 244] {
        let mut p = f.spawn("/").unwrap();
        let pid = p.ipc.pid();
        let mut args = request(&mut p, SETEXEC, 0);
        args[3] = args[0] + 768;
        args[4] = args[3] + 16;
        assert!(p.vm.write_u64(args[3], args[3] + 32));
        assert!(p.vm.write_u64(args[4], args[3] + 48));
        assert!(p.vm.guest_write_bytes(args[3] + 32, b"alias\0"));
        assert!(p.vm.guest_write_bytes(args[3] + 48, b"KEY=value\0"));
        let exec = [args[1], args[3], args[4]];
        let result = trap(&mut p, number, if number == 59 { &exec } else { &args });
        assert_eq!(result, pid as i32);
        assert_eq!(p.loaded.canonical_exe_path, "/bin/child");
        let sp = p.loaded.initial_sp;
        assert_eq!(p.vm.read_u64(sp), Some(1));
        assert_eq!(p.vm.read_u64(sp + 16), Some(0));
        assert_eq!(p.vm.read_u64(sp + 32), Some(0));
        for (offset, expected) in [(8, "alias"), (24, "KEY=value")] {
            let ptr = p.vm.read_u64(sp + offset).unwrap();
            assert_eq!(p.vm.read_cstring(ptr, 32).as_deref(), Some(expected));
        }
    }
}

#[test]
fn process_watch_reports_only_committed_exec_and_later_exit() {
    use wsm::{ipc::Client, session::Session};

    const NOTE_EXEC: u32 = 0x2000_0000;
    const NOTE_EXIT: u32 = 0x8000_0000;
    let fixture = Fixture::new();
    let session = Session::start(env!("CARGO_BIN_EXE_wsm-sessiond")).unwrap();
    let mut observer = fixture.spawn("/").unwrap();
    let mut target = fixture.spawn("/").unwrap();
    observer.ipc = Client::connect(session.connect().unwrap()).unwrap();
    target.ipc = Client::connect(session.connect().unwrap()).unwrap();
    let pid = target.ipc.pid();
    let q = trap(&mut observer, 362, &[]) as u64;
    let ch = observer.ctx.sp - 4096;
    let out = ch + 128;
    let poll = [q, 0, 0, out, 1, 0, 0, 1];
    assert!(observer.vm.guest_write_bytes(ch, &[0; 256]));
    assert!(observer.vm.write_u64(ch, pid as u64));
    assert!(observer.vm.write_u32(ch + 8, 0x1_fffb)); // EV_ADD | EVFILT_PROC
    assert!(observer.vm.write_u32(ch + 24, NOTE_EXEC | NOTE_EXIT));
    assert_eq!(trap(&mut observer, 374, &[q, ch, 1, out, 1, 0, 0, 1]), 0);

    let args = request(&mut target, SETEXEC, 0);
    assert_eq!(trap(&mut target, 244, &args), 2); // ENOENT
    assert_eq!(trap(&mut observer, 374, &poll), 0);
    install(&fixture, &[mov(16, 20), SVC]); // getpid()
    assert_eq!(trap(&mut target, 244, &args), pid as i32);
    assert_eq!(trap(&mut observer, 374, &poll), 1);
    assert_eq!(observer.vm.read_u64(out), Some(pid as u64));
    assert_eq!(observer.vm.read_u32(out + 24), Some(NOTE_EXEC));
    assert_eq!(trap(&mut observer, 374, &poll), 0);
    drop(target);
    let timeout = ch + 240;
    assert!(observer.vm.write_u64(timeout, 2));
    assert_eq!(trap(&mut observer, 369, &[q, 0, 0, out, 1, 0, timeout]), 1);
    assert_eq!(observer.vm.read_u32(out + 12), Some(NOTE_EXIT));
}

#[test]
fn failed_setexec_rolls_back_descriptor_table_and_image() {
    let f = Fixture::new();
    fs::write(f.0.join("rootfs/bin/child"), b"invalid Mach-O").unwrap();
    let mut p = f.spawn("/").unwrap();
    let args = request(&mut p, SETEXEC, 1);
    action(&mut p, &args, 0, 1, 1); // close stdout in the staged table
    assert_eq!(trap(&mut p, 244, &args), 8); // ENOEXEC
    assert_eq!(p.loaded.canonical_exe_path, "/bin/testprog");
    assert_eq!(trap(&mut p, 92, &[1, 1, 0]), 0);
    assert!(p.vm.write_u64(args[2] + 16, 8)); // truncated actions buffer
    assert_eq!(trap(&mut p, 244, &args), 22); // EINVAL
    assert_eq!(trap(&mut p, 7, &[u64::MAX, 0, 1, 0]), 10); // ECHILD
}

fn install_port_sender(f: &Fixture) {
    let mut program = vec![0xd102_03ff]; // sub sp, sp, #128
    let store = |i: u32, r: u32| 0xb900_03e0 | (i << 10) | r;
    let word = |i, v| [mov(8, v), store(i, 8)];
    for (id, size) in [(3409, 36), (3404, 24)] {
        // task_get_special_port(TASK_BOOTSTRAP_PORT), mach_ports_lookup().
        for (index, value) in [0x1513, size, 0x103, 0x903, 0, id, 0, 1, 4]
            .into_iter()
            .enumerate()
        {
            program.extend(word(index as u32, value));
        }
        program.extend([
            0x9100_03e0, // mov x0, sp
            mov(1, 3),
            mov(2, size),
            mov(3, 128),
            mov(4, 0x903),
            0x9280_03d0, // mov x16, #-31
            SVC,
            0xb940_1fe9, // ldr w9, [sp, #28] (first descriptor's name)
        ]);
        // Send a distinct message to each copied-out port.
        program.extend(word(0, 19));
        program.extend(word(1, 24));
        program.push(store(2, 9));
        program.extend(word(3, 0));
        program.extend(word(4, 0));
        program.extend(word(5, id));
        program.extend([0x9100_03e0, mov(1, 1), mov(2, 24), 0x9280_03d0, SVC]);
    }
    install(f, &program);
}

fn send_right(p: &mut DarwinProcess) -> u32 {
    let name = p.ipc.allocate(1).unwrap();
    assert_eq!(p.ipc.insert(name, name, 20), 0);
    name
}

fn port_actions(p: &mut DarwinProcess, args: &[u64; 5], ports: &[(u32, u32, u32)]) {
    let base = args[0] + 1024;
    assert!(p.vm.write_u64(args[2] + 32, 8 + 24 * ports.len() as u64));
    assert!(p.vm.write_u64(args[2] + 40, base));
    assert!(p.vm.write_u32(base, ports.len() as u32));
    assert!(p.vm.write_u32(base + 4, ports.len() as u32));
    for (i, &(kind, name, which)) in ports.iter().enumerate() {
        let action = base + 8 + i as u64 * 24;
        assert!(p.vm.write_u32(action, kind));
        assert!(p.vm.write_u32(action + 8, name));
        assert!(p.vm.write_u32(action + 20, which));
    }
}

#[test]
fn audit_port_action_joins_only_the_spawned_task() {
    let f = Fixture::new();
    // getauid(sp - 16), exit(*(uint32_t *)(sp - 16))
    install(
        &f,
        &[0xd100_43ff, 0x9100_03e0, mov(16, 353), SVC, 0xb940_03e0],
    );
    let mut p = f.spawn("/").unwrap();
    let addr = p.loaded.initial_sp - 512;
    let original = trap(&mut p, 428, &[]) as u64;
    assert_eq!(trap(&mut p, 357, &[addr, 48]), 0);
    p.vm.write_u32(addr, 501);
    p.vm.write_u32(addr + 36, 0);
    assert_eq!(trap(&mut p, 358, &[addr, 48]), 0);
    let target = trap(&mut p, 428, &[]) as u32;
    assert_ne!(trap(&mut p, 429, &[original]), 22);
    let args = request(&mut p, 0, 0);
    port_actions(&mut p, &args, &[(2, 0x503, 0)]);
    assert_eq!(trap(&mut p, 244, &args), 22);
    port_actions(&mut p, &args, &[(2, target, 0)]);
    assert_eq!(trap(&mut p, 244, &args), 0);
    let pid = p.vm.read_u32(args[0]).unwrap();
    let status = args[0] + 8;
    assert_eq!(trap(&mut p, 7, &[pid.into(), status, 0, 0]), pid as i32);
    assert_eq!(p.vm.read_u32(status), Some((501 & 255) << 8));
    assert_eq!(p.ipc.refs(target, 0), Ok(1));
    assert_eq!(trap(&mut p, 353, &[addr]), 0);
    assert_eq!(p.vm.read_u32(addr), Some(0));
    let args = request(&mut p, SETEXEC, 0);
    port_actions(&mut p, &args, &[(2, target, 0), (2, 0x503, 0)]);
    assert_eq!(trap(&mut p, 244, &args), 22);
    assert_eq!(trap(&mut p, 353, &[addr]), 0);
    assert_eq!(p.vm.read_u32(addr), Some(0));
    port_actions(&mut p, &args, &[(2, target, 0)]);
    assert_eq!(trap(&mut p, 244, &args), 501);
}

#[test]
fn inherited_and_overridden_mach_ports_deliver_to_the_parent() {
    let f = Fixture::new();
    install_port_sender(&f);
    let mut p = f.spawn("/").unwrap();
    p.ipc.claim_init().unwrap();
    let bootstrap = send_right(&mut p);
    let registered = send_right(&mut p);
    assert_eq!(p.ipc.set_bootstrap(bootstrap), Ok(0));
    assert_eq!(p.ipc.register_ports([registered, 0, 0]), 0);
    // Release user refs. Only the kernel's stashed rights should remain.
    assert_eq!(p.ipc.deallocate(registered), 0);
    assert_eq!(p.ipc.deallocate(bootstrap), 0);
    for override_ports in [false, true] {
        let args = request(&mut p, 0, 0);
        let (b, r) = if override_ports {
            let b = send_right(&mut p);
            let r = send_right(&mut p);
            port_actions(&mut p, &args, &[(0, b, 4), (4, r, 0)]);
            (b, r)
        } else {
            (bootstrap, registered)
        };
        assert_eq!(trap(&mut p, 244, &args), 0);
        let pid = p.vm.read_u32(args[0]).unwrap();
        let status = args[0] + 8;
        assert_eq!(trap(&mut p, 7, &[pid as u64, status, 0, 0]), pid as i32);
        assert_eq!(p.vm.read_u32(status), Some(0));
        for (name, id) in [(b, 3409), (r, 3404)] {
            let msg = args[0] + 256;
            assert_eq!(trap(&mut p, -31, &[msg, 0x102, 0, 128, name as u64, 0]), 0);
            assert_eq!(p.vm.read_u32(msg + 20), Some(id));
        }
    }
    assert_eq!(p.ipc.bootstrap(), Ok(bootstrap));
    assert_eq!(p.ipc.registered_port(0), Ok(registered));
}

#[test]
fn setexec_port_changes_are_atomic_and_clear_unspecified_slots() {
    let f = Fixture::new();
    install(&f, &[mov(0, 0)]);
    let mut p = f.spawn("/").unwrap();
    let original = send_right(&mut p);
    let replacement = send_right(&mut p);
    assert_eq!(p.ipc.set_bootstrap(original), Ok(0));
    assert_eq!(p.ipc.register_ports([original, original, original]), 0);
    let args = request(&mut p, SETEXEC, 0);
    port_actions(&mut p, &args, &[(0, replacement, 4), (4, 0xdead, 0)]);
    assert_eq!(trap(&mut p, 244, &args), 22);
    assert_eq!(p.ipc.bootstrap(), Ok(original));
    assert_eq!(p.ipc.registered_port(0), Ok(original));
    port_actions(&mut p, &args, &[(0, replacement, 4), (4, replacement, 0)]);
    assert_eq!(trap(&mut p, 244, &args), 0);
    assert_eq!(p.ipc.bootstrap(), Ok(replacement));
    assert_eq!(p.ipc.registered_port(0), Ok(replacement));
    assert_eq!(p.ipc.registered_port(1), Ok(0));
    assert_eq!(p.ipc.registered_port(2), Ok(0));
}

#[test]
fn mig_register_and_set_special_validate_copy_send_descriptors() {
    let f = Fixture::new();
    let mut p = f.spawn("/").unwrap();
    let name = send_right(&mut p);
    let msg = p.loaded.initial_sp - 512;
    for (id, count, size) in [(3403, 3, 64), (3410, 1, 52)] {
        for malformed in [true, false] {
            assert!(p.vm.guest_write_bytes(msg, &[0; 128]));
            for (i, w) in [0x80001513, size, 0x103, 0x903, 0, id, count]
                .into_iter()
                .enumerate()
            {
                assert!(p.vm.write_u32(msg + i as u64 * 4, w));
            }
            for i in 0..count as u64 {
                let descriptor = msg + 28 + i * 12;
                assert!(p.vm.write_u32(descriptor, name));
                assert!(p.vm.write_u32(descriptor + 8, 19 << 16));
            }
            if id == 3410 {
                assert!(p.vm.write_u32(msg + 48, 4));
            }
            if malformed {
                assert!(p.vm.write_u32(msg + 24 + 12 * count as u64, (19 << 16) | (1 << 24)));
            }
            assert_eq!(trap(&mut p, -31, &[msg, 3, size as u64, 128, 0x903, 0]), 0);
            assert_eq!(
                p.vm.read_u32(msg + 32),
                Some(if malformed { (-304i32) as u32 } else { 0 })
            );
            let slot = if id == 3403 {
                p.ipc.registered_port(2)
            } else {
                p.ipc.bootstrap()
            };
            assert_eq!(slot, Ok(if malformed { 0 } else { name }));
        }
    }
}
