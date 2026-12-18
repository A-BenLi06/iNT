// SPDX-License-Identifier: GPL-3.0-only
pub mod ipc;
pub mod session;
pub mod shared;
pub mod vm;

use ipc::Client;
use vm::{GUEST_PAGE_SIZE, PROT_READ, PROT_WRITE, VmSpace};

const BUF: u64 = 0x2_0010_0000;
const SERVICE: &str = "iuwp.phase3.echo";
const INVALID: u32 = 4;
const RW: u32 = PROT_READ | PROT_WRITE;

pub struct Task(Client, VmSpace);

fn staging() -> Result<VmSpace, String> {
    let mut vm = VmSpace::new();
    vm.map_anon_fixed(BUF, GUEST_PAGE_SIZE, PROT_READ, RW)?;
    vm.protect(BUF, GUEST_PAGE_SIZE, RW)?;
    Ok(vm)
}

#[unsafe(no_mangle)]
pub extern "C" fn phase3_open() -> *mut Task {
    let Ok(Some(conn)) = session::Connection::from_env() else {
        return std::ptr::null_mut();
    };
    let (Ok(client), Ok(vm)) = (Client::connect(conn), staging()) else {
        return std::ptr::null_mut();
    };
    Box::into_raw(Box::new(Task(client, vm)))
}

/// # Safety
/// Release a live handle from phase3_open exactly once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn phase3_close(task: *mut Task) {
    drop(unsafe { Box::from_raw(task) });
}

/// # Safety
/// # Safety
/// The host owns this task exclusively until phase3_close.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn phase3_control(task: &mut Task, op: u32, port: u32) -> u32 {
    let client = &mut task.0;
    match op {
        1 => client.allocate(1).unwrap_or(0),
        2 => client.publish(SERVICE, port),
        3 => {
            let start = std::time::Instant::now();
            while start.elapsed().as_secs() < 5 {
                if let Ok(name) = client.lookup(SERVICE) {
                    return name;
                }
                std::thread::sleep(std::time::Duration::from_millis(10));
            }
            0
        }
        _ => INVALID,
    }
}

/// # Safety
/// Caller supplies an exclusive task and a 36-byte host scratch buffer.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn phase3_message(
    task: &mut Task, port: u32, options: u64, timeout: u32, data: &mut [u8; 36],
) -> u32 {
    let Task(client, vm) = task;
    match options & 3 {
        1 => {
            let bits = u32::from_le_bytes(data[..4].try_into().unwrap());
            if !matches!(bits, 0x1513 | 18) || data[4..8] != 28u32.to_le_bytes()
                || !vm.guest_write_bytes(BUF, &data[..28]) {
                return INVALID;
            }
            client.mach_msg(vm, BUF, 28, 0, 0, 0, options, timeout)
        }
        2 => {
            let result = client.mach_msg(vm, 0, 0, BUF, 36, port, options, timeout);
            if result != 0 { return result; }
            if !vm.guest_read_bytes(BUF, data) || data[4..8] != 28u32.to_le_bytes() {
                return INVALID;
            }
            0
        }
        _ => INVALID,
    }
}

#[test]
fn maximum_protection() {
    let mut vm = staging().unwrap();
    assert!(vm.protect(BUF, GUEST_PAGE_SIZE, vm::PROT_EXEC).is_err());
    assert!(vm.guest_write_bytes(BUF, &[42]));
    // Reproduce probe_map's old (prot, prot) contract, then supply the
    // actual maximum for a read-only mapping which may later become RW.
    let page = BUF + GUEST_PAGE_SIZE;
    for max in [PROT_READ, RW] {
        vm.map_bytes_fixed(page, GUEST_PAGE_SIZE, &[], PROT_READ, max, false).unwrap();
        assert_eq!(vm.protect(page, GUEST_PAGE_SIZE, RW).is_ok(), max == RW);
        vm.unmap(page, GUEST_PAGE_SIZE);
    }
}
