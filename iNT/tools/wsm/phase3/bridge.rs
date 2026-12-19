// SPDX-License-Identifier: GPL-3.0-only
pub mod ipc;
pub mod session;
pub mod shared;
pub mod vm;
mod boot;
mod private;
mod trust;

use ipc::Client;
use shared::SharedMapping;
use std::sync::Arc;
use vm::{GUEST_PAGE_SIZE, PROT_READ, PROT_WRITE, VmSpace};

const BUF: u64 = 0x2_0010_0000;
const STAGING: u64 = 5 * GUEST_PAGE_SIZE;
const INVALID: u32 = 4;
const RW: u32 = PROT_READ | PROT_WRITE;

pub struct Task(Client, VmSpace);

fn staging() -> Result<VmSpace, String> {
    let mut vm = VmSpace::new();
    vm.map_anon_fixed(BUF, STAGING, PROT_READ, RW)?;
    vm.protect(BUF, STAGING, RW)?;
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
/// The host owns this task exclusively. Never return raw names to guests.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn phase3_v2_control(task: &mut Task, op: u32, port: u32, arg: u32) -> u32 {
    let client = &mut task.0;
    match op {
        1 => client.allocate(1).unwrap_or(0),
        2 | 3 => {
            let Ok(key) = std::env::var("IUWP_IPC_SERVICE") else { return 0 };
            if op == 2 { client.publish(&key, port) } else { client.lookup(&key).unwrap_or(0) }
        }
        4 => client.destroy(port),
        5 => client.insert(port, port, 20),
        6 => client.deallocate(port),
        7 => client.port_type(port).unwrap_or(0),
        8 => client.set_qlimit(port, arg),
        9 => client.pid(),
        10 => client.status(port).map(|s| s[6]).unwrap_or(0),
        11 => client.last_sender(),
        13 => u32::from(client.disconnected()),
        14 => client.service_generation(arg != 0),
        15 => client.status(port).map(|s| s[4]).unwrap_or(0),
        12 => std::env::var("IUWP_IPC_SERVICE")
            .ok()
            .and_then(|key| client.check_in(&key).ok())
            .unwrap_or(0),
        _ => INVALID,
    }
}

/// # Safety
/// The task is live and exclusively borrowed. The name covers len readable
/// bytes supplied by the host bootstrap bridge.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn phase3_named_service(
    task: &mut Task, name: *const u8, len: usize, check_in: u32,
) -> u32 {
    if !(1..128).contains(&len) || name.is_null() { return 0; }
    let Ok(name) = std::str::from_utf8(unsafe { std::slice::from_raw_parts(name, len) }) else {
        return 0;
    };
    match check_in {
        0 => task.0.lookup(name),
        1 => task.0.check_in(name),
        _ => return 0,
    }.unwrap_or(0)
}

/// # Safety
/// Caller supplies an exclusive task and an initialized host buffer of len bytes.
/// The disjoint auxiliary vector has aux_len readable bytes on send,
/// or 1024 writable bytes on receive. Its length is returned separately.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn phase3_v3_message(
    task: &mut Task, port: u32, ptr: *mut u8, len: u32, timeout: u32,
    extra: *mut u8, aux_len: &mut u32,
) -> u32 {
    if *aux_len > 1024 || (*aux_len > 0 && extra.is_null()) || (port != 0 && *aux_len != 1024) {
        return INVALID;
    }
    let mut aux = Vec::new();
    if !(24..=65536).contains(&len) || ptr.is_null() { return INVALID; }
    let data = unsafe { std::slice::from_raw_parts_mut(ptr, len as usize) };
    let Task(client, vm) = task;
    if port == 0 {
        if !vm.guest_write_bytes(BUF, data) { return INVALID; }
        if *aux_len != 0 {
            aux.extend_from_slice(unsafe { std::slice::from_raw_parts(extra, *aux_len as usize) });
        }
        return client.mach_msg_aux(vm, BUF, len, 0, 0, 0, 0x11, timeout, &mut aux);
    }
    // WSM adds a minimal trailer. The host constructs the requested trailer
    // at delivery, after resolving guest names and the local context.
    let result = client.mach_msg_aux(vm, 0, 0, BUF, len + 8, port, 0x102, 0, &mut aux);
    if result != 0 { return result; }
    if aux.len() > *aux_len as usize { return INVALID; }
    *aux_len = aux.len() as u32;
    unsafe { std::ptr::copy_nonoverlapping(aux.as_ptr(), extra, aux.len()) };
    let size = vm.read_u32(BUF + 4).unwrap_or(0);
    if !(24..=len).contains(&size) || !vm.guest_read_bytes(BUF, &mut data[..size as usize]) {
        return INVALID;
    }
    0
}

// The transport VM has no running CPU. Flush its pending translation cache
// invalidations whenever a temporary OOL address is retired.
fn retire(vm: &mut VmSpace, addr: u64, len: u32) {
    vm.unmap(addr, len as u64);
    let _ = vm.take_icache_invalidations();
}

/// # Safety
/// Only the session owner may call this function. Sending creates a private
/// snapshot section. On receive, addr must come from WSM's copy_out.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn phase3_section(
    task: &mut Task, addr: &mut u64, len: u32, lease: &mut *const SharedMapping,
) -> *mut u8 {
    if len == 0 || len > 16 << 20 { return std::ptr::null_mut(); }
    let vm = &mut task.1;
    let size = len as usize;
    if *addr == 0 {
        let Ok(mapping) = SharedMapping::create(size).map(Arc::new) else {
            return std::ptr::null_mut();
        };
        let Ok(base) = vm.import_shared(mapping.clone()) else { return std::ptr::null_mut() };
        *addr = base;
        // Sender keeps the view alive in the transport VM until send finishes.
        return mapping.page_ptr(0);
    }
    let mapping = vm.shared_mapping(*addr, size).or_else(|| {
        // WSM promotes only full pages. For an unaligned length, copy into
        // a private, zero-padded section to avoid exposing trailing bytes.
        let private = SharedMapping::create(size).ok()?;
        let bytes = unsafe { std::slice::from_raw_parts_mut(private.page_ptr(0), size) };
        vm.guest_read_bytes(*addr, bytes).then(|| Arc::new(private))
    });
    retire(vm, *addr, len);
    let Some(mapping) = mapping else { return std::ptr::null_mut() };
    let view = mapping.page_ptr(0);
    *lease = Arc::into_raw(mapping);
    view
}

/// # Safety
/// A non-null lease is returned by phase3_section and consumed exactly once.
/// For an outgoing section the task remains alive through this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn phase3_release_section(
    task: *mut Task, addr: u64, len: u32, lease: *const SharedMapping,
) {
    if lease.is_null() {
        retire(&mut unsafe { &mut *task }.1, addr, len);
    } else {
        drop(unsafe { Arc::from_raw(lease) });
    }
}

#[test]
fn maximum_protection() {
    let mut vm = staging().unwrap();
    assert!(vm.protect(BUF, GUEST_PAGE_SIZE, vm::PROT_EXEC).is_err());
    assert!(vm.guest_write_bytes(BUF, &[42]));
    // Reproduce probe_map's old (prot, prot) contract, then supply the
    // actual maximum for a read-only mapping which may later become RW.
    let page = BUF + STAGING;
    for max in [PROT_READ, RW] {
        vm.map_bytes_fixed(page, GUEST_PAGE_SIZE, &[], PROT_READ, max, false).unwrap();
        assert_eq!(vm.protect(page, GUEST_PAGE_SIZE, RW).is_ok(), max == RW);
        vm.unmap(page, GUEST_PAGE_SIZE);
    }
}
